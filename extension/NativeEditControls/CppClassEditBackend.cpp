#include "CppClassEditBackend.h"
#include "CppRenameChecks.h"

#include "ExplorerClasses.h"

#include <classmodel/codeindex.h>
#include <cpptools/compileflags.h>
#include <cpptools/parser.h>
#include <cpptools_codegen/classbody.h>
#include <cpptools_codegen/memberedits.h>
#include <cpptools_codegen/projectedits.h>
#include <cmakemodel/editor.h>

#include <newui/utils.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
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
                // A template's definition after the class in the header (not one written in the class).
                out.headerDefinitionLine = m->definition && out.definitionLine == 0 && sameFile(m->definition->file, headerOf(type)) &&
                                                   m->definition->line != m->decl.line
                                               ? m->definition->line
                                               : 0;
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

        // A use of a member, as it was when the edit was planned (a deleted member's uses outlive its index entry).
        struct Use
        {
            std::string file;
            std::size_t line = 0;
            std::string lineText;   // the line as it was, trimmed ("" unknown: reported where it was)
            std::string where;      // the function or class it is in
        };

        // The compile check's errors before the edit, once worked out (on the worker), by key (file, message, line text).
        struct CompileBaseline
        {
            bool ready = false;
            std::map<std::string, std::size_t> errors;
        };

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
            std::vector<Use> uses;                   // a deleted member's uses outside its own declaration and definition
            std::vector<std::string> compileFiles;   // what the compile check parses, nearest first (capped)
            std::size_t compileCandidates = 0;       // how many it would have parsed uncapped
            std::map<std::string, std::string> textsBefore;   // the edited files' text before the edit, by key()
            std::function<std::vector<std::string>(const std::string&)> flags;
            std::shared_ptr<CompileBaseline> baseline;
            bool deleted = false;                    // the edit deletes it: errors go on the class's row
            std::string rowId;                       // where its errors show when not the member's (a rename's new id)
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

        std::string trimmed(const std::string& text)
        {
            const std::size_t a = text.find_first_not_of(" \t\r\n");
            if (a == std::string::npos) {
                return std::string();
            }
            const std::size_t b = text.find_last_not_of(" \t\r\n");
            return text.substr(a, b - a + 1);
        }

        // Line `line` (1-based) of text, without its line break; "" past the end.
        std::string lineAt(const std::string& text, std::size_t line)
        {
            std::size_t at = 0;
            for (std::size_t n = 1; n < line; ++n) {
                at = text.find('\n', at);
                if (at == std::string::npos) {
                    return std::string();
                }
                ++at;
            }
            const std::size_t end = text.find('\n', at);
            return text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        }

        // The line nearest `line` whose trimmed text is `wanted`; 0 when none.
        std::size_t findLine(const std::string& text, const std::string& wanted, std::size_t line)
        {
            std::size_t best = 0;
            std::size_t bestDistance = 0;
            std::size_t n = 1;
            std::size_t at = 0;
            while (at <= text.size()) {
                const std::size_t end = text.find('\n', at);
                const std::string candidate = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
                if (trimmed(candidate) == wanted) {
                    const std::size_t distance = n > line ? n - line : line - n;
                    if (best == 0 || distance < bestDistance) {
                        best = n;
                        bestDistance = distance;
                    }
                }
                if (end == std::string::npos) {
                    break;
                }
                at = end + 1;
                ++n;
            }
            return best;
        }

        // Each use of a deleted member that is still in the code: an error at the use and on the class's row. None while the
        // class declares the member again.
        std::vector<EditDiagnostic> deleteCheck(const Subject& s, const EditCheckInput& input)
        {
            std::vector<EditDiagnostic> out;
            const std::string* header = textIn(input, s.header);
            if (header != nullptr && lineNow(*header, s) != 0) {
                return out;
            }
            for (const Use& u : s.uses) {
                if (input.cancelled()) {
                    return {};
                }
                std::size_t line = u.line;
                std::size_t column = 0;
                const std::string* text = textIn(input, u.file);
                if (text != nullptr && !u.lineText.empty()) {
                    line = findLine(*text, u.lineText, u.line);
                    if (line == 0) {
                        continue;   // that line changed: the use is gone (the compile check sees what is left)
                    }
                    const std::size_t name = lineAt(*text, line).find(s.target.name);
                    column = name == std::string::npos ? 0 : name + 1;
                }
                EditDiagnostic d;
                d.path = wide(u.file);
                d.line = line;
                d.column = column;
                d.isError = true;
                d.message = "'" + s.target.name + "' was deleted from " + s.className + (u.where.empty() ? std::string() : ": used in " + u.where);
                d.symbolId = s.classId;
                out.push_back(std::move(d));
            }
            return out;
        }

        // Errors a compile reports in `files` with `buffers` standing in for their files, by key, with one diagnostic each.
        struct CompileError
        {
            std::string key;
            cpptools::Diagnostic diagnostic;
        };

        std::vector<CompileError> compileErrors(const Subject& s, const std::vector<cpptools::UnsavedFile>& buffers,
                                                const EditCheckInput& input, bool& cancelled)
        {
            std::vector<CompileError> out;
            std::set<std::string> seen;   // file, line, message: a header's error comes once, however many files include it
            cpptools::Parser parser;
            for (const std::string& file : s.compileFiles) {
                if (input.cancelled()) {
                    cancelled = true;
                    return {};
                }
                const std::vector<std::string> args = s.flags ? s.flags(file) : cpptools::compileFlagsFor(file).args;
                for (const cpptools::Diagnostic& d : parser.diagnose(fs::u8path(file).make_preferred().u8string(), buffers, args)) {
                    if (d.severity != cpptools::Severity::Error && d.severity != cpptools::Severity::Fatal) {
                        continue;
                    }
                    if (!seen.insert(key(d.location.file) + "\n" + std::to_string(d.location.line) + "\n" + d.message).second) {
                        continue;
                    }
                    std::string text;
                    for (const cpptools::UnsavedFile& b : buffers) {
                        if (sameFile(b.path, d.location.file)) {
                            text = lineAt(b.text, d.location.line);
                        }
                    }
                    out.push_back(CompileError{ key(d.location.file) + "\n" + d.message + "\n" + trimmed(text), d });
                }
            }
            return out;
        }

        // What a compile says now that it didn't say before the edit: each new error at its place and on the member's row
        // (the class's, for a deleted member). `skip`: lines another check of this edit already reports (file key, line).
        std::vector<EditDiagnostic> compileCheck(const Subject& s, const EditCheckInput& input, const std::set<std::pair<std::string, std::size_t>>& skip)
        {
            std::vector<EditDiagnostic> out;
            if (s.compileFiles.empty() || s.baseline == nullptr) {
                return out;
            }
            std::vector<cpptools::UnsavedFile> now;
            for (const auto& file : input.files) {
                now.push_back(cpptools::UnsavedFile{ fs::path(file.first).make_preferred().u8string(), file.second });
            }
            bool cancelled = false;
            if (!s.baseline->ready) {
                // Before: the same files, the edited ones as they were.
                std::vector<cpptools::UnsavedFile> before = now;
                for (cpptools::UnsavedFile& b : before) {
                    auto old = s.textsBefore.find(key(b.path));
                    if (old != s.textsBefore.end()) {
                        b.text = old->second;
                    }
                }
                std::map<std::string, std::size_t> counts;
                for (const CompileError& e : compileErrors(s, before, input, cancelled)) {
                    ++counts[e.key];
                }
                if (cancelled) {
                    return {};
                }
                s.baseline->errors = std::move(counts);
                s.baseline->ready = true;
            }
            std::map<std::string, std::size_t> left = s.baseline->errors;
            const std::string row = !s.rowId.empty() ? s.rowId : s.deleted ? s.classId : s.memberId;
            for (const CompileError& e : compileErrors(s, now, input, cancelled)) {
                auto known = left.find(e.key);
                if (known != left.end() && known->second > 0) {
                    --known->second;
                    continue;
                }
                if (skip.count({ key(e.diagnostic.location.file), e.diagnostic.location.line }) != 0) {
                    continue;
                }
                EditDiagnostic d;
                d.path = wide(e.diagnostic.location.file);
                d.line = e.diagnostic.location.line;
                d.column = e.diagnostic.location.column;
                d.isError = true;
                d.message = e.diagnostic.message;
                d.symbolId = row;
                out.push_back(std::move(d));
            }
            if (cancelled) {
                return {};
            }
            if (s.compileCandidates > s.compileFiles.size()) {
                EditDiagnostic d = note(s, s.target.owner.line, "the compile check read " + std::to_string(s.compileFiles.size()) +
                                                                  " of " + std::to_string(s.compileCandidates) +
                                                                  " files (those nearest " + fs::u8path(s.header).filename().u8string() + ")");
                d.symbolId = row;
                out.push_back(std::move(d));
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

    namespace
    {
        // What a project-wide edit reads: the texts of the files it touches (as the buffers have them) and the index,
        // brought up to date for those files first.
        struct ProjectReading
        {
            const EditContext* context = nullptr;
            std::shared_ptr<const classmodel::CodeIndex> index;
            cg::FileTexts texts;   // by the index's path

            const std::string& text(const std::string& file)
            {
                auto it = texts.find(file);
                if (it == texts.end()) {
                    it = texts.emplace(file, context->textOf(wide(file))).first;
                }
                return it->second;
            }
        };

        // A declaration's name, as a site.
        cg::NameSite nameSiteOf(ProjectReading& reading, const classmodel::CodeDeclaration& d)
        {
            cg::NameSite site;
            site.file = d.file;
            site.line = d.line;
            site.column = d.column;
            site.offset = cg::offsetOf(reading.text(d.file), d.line, d.column);
            return site;
        }

        // The declarations' names and the references of `ids` (references at a declaration's name count once).
        std::vector<cg::NameSite> sitesOf(ProjectReading& reading, const std::vector<std::string>& ids, bool declarations, bool references)
        {
            std::vector<cg::NameSite> out;
            std::set<std::pair<std::string, std::size_t>> names;
            for (const std::string& id : ids) {
                for (const classmodel::CodeDeclaration& d : reading.index->declarationsOf(id)) {
                    const cg::NameSite site = nameSiteOf(reading, d);
                    if (site.offset == std::string::npos) {
                        continue;
                    }
                    names.insert({ key(site.file), site.offset });
                    if (declarations) {
                        out.push_back(site);
                    }
                }
            }
            if (!references) {
                return out;
            }
            for (const std::string& id : ids) {
                for (const classmodel::CodeReference& ref : reading.index->referencesTo(id)) {
                    if (names.count({ key(ref.file), ref.offset }) != 0) {
                        continue;
                    }
                    reading.text(ref.file);
                    cg::NameSite site;
                    site.file = ref.file;
                    site.offset = ref.offset;
                    site.line = ref.line;
                    site.column = ref.column;
                    site.inMacro = ref.inMacro;
                    out.push_back(site);
                }
            }
            return out;
        }

        // The index, once it has read the files these ids are declared and used in as they are now (each one it read
        // differently is read again, waiting briefly).
        void refreshFor(ProjectReading& reading, const std::vector<std::string>& ids)
        {
            if (!reading.context->reindex) {
                return;
            }
            std::set<std::string> files;
            for (const std::string& id : ids) {
                for (const classmodel::CodeDeclaration& d : reading.index->declarationsOf(id)) {
                    files.insert(d.file);
                }
                for (const classmodel::CodeReference& ref : reading.index->referencesTo(id)) {
                    files.insert(ref.file);
                }
            }
            for (const std::string& file : files) {
                const std::string& text = reading.text(file);
                if (!reading.index->readText(file, text)) {
                    if (std::shared_ptr<const classmodel::CodeIndex> fresh = reading.context->reindex(file, text)) {
                        reading.index = fresh;
                    }
                }
            }
        }

        // A method and the methods it overrides or is overridden by, across the classes: changing one alone breaks the
        // override. (type, method) pairs, the method itself first.
        std::vector<std::pair<const classmodel::Type*, const classmodel::Method*>> virtualFamily(const ClassSnapshot& classes,
                                                                                                const classmodel::Type& type,
                                                                                                const classmodel::Method& method)
        {
            std::vector<std::pair<const classmodel::Type*, const classmodel::Method*>> out{ { &type, &method } };
            if (!method.isVirtual && !method.isPure && !method.isOverride) {
                return out;
            }
            // The topmost base that declares the slot, then every class that overrides it below that.
            const classmodel::Type* top = &type;
            const classmodel::Method* topMethod = &method;
            for (;;) {
                const classmodel::Type* base = nullptr;
                const classmodel::Method* up = overriddenBy(classes, *top, *topMethod, &base);
                if (up == nullptr) {
                    break;
                }
                top = base;
                topMethod = up;
            }
            std::set<std::string> seen{ method.id };
            if (topMethod != &method) {
                out.push_back({ top, topMethod });
                seen.insert(topMethod->id);
            }
            for (const auto& entry : classes.types) {
                for (const classmodel::Method& m : entry.second->methods) {
                    if (seen.count(m.id) != 0 || !sameSlot(m, *topMethod)) {
                        continue;
                    }
                    // Derived from `top`?
                    std::vector<std::string> pending(entry.second->baseIds.begin(), entry.second->baseIds.end());
                    std::set<std::string> visited;
                    bool derived = false;
                    for (std::size_t i = 0; i < pending.size() && !derived; ++i) {
                        if (!visited.insert(pending[i]).second) {
                            continue;
                        }
                        derived = pending[i] == top->id;
                        if (const classmodel::Type* b = classes.find(pending[i])) {
                            pending.insert(pending.end(), b->baseIds.begin(), b->baseIds.end());
                        }
                    }
                    if (derived) {
                        out.push_back({ entry.second.get(), &m });
                        seen.insert(m.id);
                    }
                }
            }
            return out;
        }

        // The classes derived from `classId`, at any depth.
        std::vector<const classmodel::Type*> derivedFrom(const ClassSnapshot& classes, const std::string& classId)
        {
            std::vector<const classmodel::Type*> out;
            for (const auto& entry : classes.types) {
                std::vector<std::string> pending(entry.second->baseIds.begin(), entry.second->baseIds.end());
                std::set<std::string> visited;
                for (std::size_t i = 0; i < pending.size(); ++i) {
                    if (!visited.insert(pending[i]).second) {
                        continue;
                    }
                    if (pending[i] == classId) {
                        out.push_back(entry.second.get());
                        break;
                    }
                    if (const classmodel::Type* b = classes.find(pending[i])) {
                        pending.insert(pending.end(), b->baseIds.begin(), b->baseIds.end());
                    }
                }
            }
            return out;
        }

        bool hasMember(const classmodel::Type& type, const std::string& name, const std::set<std::string>& except)
        {
            for (const classmodel::Field& f : type.fields) {
                if (f.name == name && except.count(f.id) == 0) {
                    return true;
                }
            }
            for (const classmodel::Method& m : type.methods) {
                if (m.name == name && except.count(m.id) == 0) {
                    return true;
                }
            }
            return false;
        }

        // An id with a name in it renamed: "c:@S@Shape@F@shapeAt#I#I#" with shapeAt -> cellAt. The last whole segment.
        std::string renamedId(const std::string& id, const std::string& oldName, const std::string& newName)
        {
            std::size_t at = id.rfind("@" + oldName);
            while (at != std::string::npos) {
                const std::size_t end = at + 1 + oldName.size();
                if (end == id.size() || id[end] == '@' || id[end] == '#' || id[end] == '>') {
                    return id.substr(0, at + 1) + newName + id.substr(end);
                }
                at = at == 0 ? std::string::npos : id.rfind("@" + oldName, at - 1);
            }
            return id;
        }

        // The old name as a whole word in a file the index doesn't read: (line, column), at most `limit`.
        std::vector<std::pair<std::size_t, std::size_t>> wordIn(const std::string& text, const std::string& word, std::size_t limit)
        {
            std::vector<std::pair<std::size_t, std::size_t>> out;
            const auto identChar = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; };
            std::size_t line = 1;
            std::size_t lineStart = 0;
            std::size_t scanned = 0;
            for (std::size_t at = text.find(word); at != std::string::npos && out.size() < limit; at = text.find(word, at + 1)) {
                for (; scanned < at; ++scanned) {
                    if (text[scanned] == '\n') {
                        ++line;
                        lineStart = scanned + 1;
                    }
                }
                if ((at > 0 && identChar(text[at - 1])) || (at + word.size() < text.size() && identChar(text[at + word.size()]))) {
                    continue;
                }
                out.push_back({ line, at - lineStart + 1 });
            }
            return out;
        }

        // A place the edit couldn't change, while the old text is still there.
        struct Leftover
        {
            std::string file;
            std::size_t line = 0;
            std::size_t column = 0;
            std::string lineText;   // trimmed, as it was
            std::string message;
            bool isError = false;
        };

        std::vector<EditDiagnostic> leftoverCheck(const std::vector<Leftover>& leftovers, const std::string& word,
                                                  const std::string& row, const EditCheckInput& input)
        {
            std::vector<EditDiagnostic> out;
            for (const Leftover& l : leftovers) {
                std::size_t line = l.line;
                if (const std::string* text = textIn(input, l.file)) {
                    line = l.lineText.empty() ? l.line : findLine(*text, l.lineText, l.line);
                    if (line == 0 || (l.lineText.empty() && lineAt(*text, line).find(word) == std::string::npos)) {
                        continue;   // changed by hand since
                    }
                }
                EditDiagnostic d;
                d.path = wide(l.file);
                d.line = line;
                d.column = l.column;
                d.isError = l.isError;
                d.message = l.message;
                d.symbolId = row;
                out.push_back(std::move(d));
            }
            return out;
        }

        std::string spelledInclude(const std::string& from, const std::string& header)
        {
            const fs::path relative = fs::u8path(header).lexically_relative(fs::u8path(from).parent_path());
            return relative.empty() ? fs::u8path(header).filename().u8string() : relative.generic_u8string();
        }

        bool isSourceFile(const std::string& path)
        {
            const std::string extension = newui::toLowerCase(fs::u8path(path).extension().u8string());
            return extension == ".cpp" || extension == ".cc" || extension == ".cxx" || extension == ".c";
        }
    }

    namespace
    {
        std::pair<int, std::size_t> fileDistance(const std::string& header, const std::string& file);

        // The compile check of a project-wide edit: the files it changed (sources nearest the header first, then headers),
        // with their text before, capped.
        Subject projectSubject(const classmodel::Type& type, const std::string& memberId, const std::string& rowId,
                               const std::vector<cg::FileText>& changed, const std::vector<std::string>& alsoRead,
                               const CppClassEditBackend::FlagsProvider& flags, std::size_t cap)
        {
            Subject s;
            s.classId = type.id;
            s.className = type.name;
            s.qualifiedName = type.qualifiedName;
            s.header = headerOf(type);
            s.target.owner = classTarget(type);
            s.memberId = memberId;
            s.rowId = rowId;
            std::vector<std::string> files;
            for (const cg::FileText& f : changed) {
                s.textsBefore[key(f.path)] = f.before;
                files.push_back(f.path);
            }
            for (const std::string& f : alsoRead) {
                bool known = false;
                for (const std::string& g : files) {
                    known = known || sameFile(f, g);
                }
                if (!known) {
                    files.push_back(f);
                }
            }
            std::stable_sort(files.begin(), files.end(), [&s](const std::string& a, const std::string& b) {
                if (isSourceFile(a) != isSourceFile(b)) {
                    return isSourceFile(a);
                }
                return fileDistance(s.header, a) < fileDistance(s.header, b);
            });
            s.compileCandidates = files.size();
            if (files.size() > cap) {
                files.resize(cap);
            }
            s.compileFiles = std::move(files);
            s.flags = flags;
            s.baseline = std::make_shared<CompileBaseline>();
            return s;
        }

        void addLeftovers(std::vector<Leftover>& out, ProjectReading& reading, const std::vector<cg::Unreached>& unreached)
        {
            for (const cg::Unreached& u : unreached) {
                Leftover l;
                l.file = u.file;
                l.line = u.line;
                l.column = u.column;
                l.lineText = trimmed(lineAt(reading.text(u.file), u.line));
                l.message = u.message;
                l.isError = u.isError;
                out.push_back(std::move(l));
            }
        }

        // The edit's files from the texts the planners left (each changed file once, against the text it was planned on).
        void fill(ClassEdit& edit, const cg::FileTexts& before, const cg::FileTexts& after, std::vector<cg::FileText>& changed)
        {
            for (const auto& entry : after) {
                const auto was = before.find(entry.first);
                if (was == before.end() || was->second == entry.second) {
                    continue;
                }
                const cg::TextReplacement r = cg::replacementBetween(was->second, entry.second);
                ClassEditFile file;
                file.path = wide(entry.first);
                file.edits.push_back(ByteEdit{ r.offset, r.length, r.text });
                edit.files.push_back(std::move(file));
                changed.push_back({ entry.first, was->second, entry.second });
            }
        }

        void apply(cg::FileTexts& texts, const cg::ProjectEditResult& result)
        {
            for (const cg::FileText& f : result.files) {
                texts[f.path] = f.after;
            }
        }

        // The header with what `typeText` names: each class's header included, or a forward declaration when a pointer or
        // reference is all it needs (not for the class itself or a header already reached), and the standard headers it
        // needs that the file doesn't include itself.
        std::string withHeadersFor(const EditContext& context, const classmodel::CodeIndex& index, const classmodel::Type& type,
                                   const std::string& headerPath, std::string header, const std::string& typeText, bool definitionNeeded)
        {
            for (const std::string& name : cg::namesIn(typeText)) {
                const std::size_t colon = name.rfind("::");
                const std::string last = colon == std::string::npos ? name : name.substr(colon + 2);
                const classmodel::Type* named = nullptr;
                for (const auto& entry : context.classes->types) {
                    if (entry.second->qualifiedName == name || (named == nullptr && entry.second->name == last)) {
                        named = entry.second.get();
                    }
                }
                if (named == nullptr || named->id == type.id || sameFile(headerOf(*named), headerPath) ||
                    index.reaches(headerPath, headerOf(*named))) {
                    continue;
                }
                header = definitionNeeded || cg::needsDefinition(typeText, named->name)
                             ? cg::withInclude(header, spelledInclude(headerPath, headerOf(*named)))
                             : cg::withForwardDeclaration(header, named->qualifiedName, named->kind == classmodel::TypeKind::Struct);
            }
            for (const std::string& standard : cg::standardHeadersFor(typeText)) {
                header = cg::withSystemInclude(header, standard);
            }
            return header;
        }

        std::string scopeOf(const std::string& qualifiedName);

        // How `holder`'s code names `target`: its qualified name less the namespaces they share.
        std::string spelledFrom(const classmodel::Type& holder, const classmodel::Type& target)
        {
            const std::string scope = scopeOf(holder.qualifiedName);
            std::string name = target.qualifiedName;
            for (std::string s = scope; !s.empty();) {
                if (name.compare(0, s.size() + 2, s + "::") == 0) {
                    return name.substr(s.size() + 2);
                }
                const std::size_t colon = s.rfind("::");
                s = colon == std::string::npos ? std::string() : s.substr(0, colon);
            }
            return name;
        }

        // Whether a class is a newui component (its owner frees it): newui::Component among its bases outside the project.
        bool isComponent(const ClassSnapshot& classes, const classmodel::Type& type)
        {
            std::vector<const classmodel::Type*> pending{ &type };
            std::set<std::string> seen;
            for (std::size_t i = 0; i < pending.size(); ++i) {
                if (!seen.insert(pending[i]->id).second) {
                    continue;
                }
                for (const std::string& b : pending[i]->outsideBases) {
                    if (b == "newui::Component") {
                        return true;
                    }
                }
                for (const std::string& id : pending[i]->baseIds) {
                    if (const classmodel::Type* base = classes.find(id)) {
                        pending.push_back(base);
                    }
                }
            }
            return false;
        }

        // Whether `derived` reaches `base` through its bases.
        bool derivesFrom(const ClassSnapshot& classes, const classmodel::Type& derived, const classmodel::Type& base)
        {
            std::vector<std::string> pending(derived.baseIds.begin(), derived.baseIds.end());
            std::set<std::string> seen;
            for (std::size_t i = 0; i < pending.size(); ++i) {
                if (pending[i] == base.id) {
                    return true;
                }
                if (!seen.insert(pending[i]).second) {
                    continue;
                }
                if (const classmodel::Type* t = classes.find(pending[i])) {
                    pending.insert(pending.end(), t->baseIds.begin(), t->baseIds.end());
                }
            }
            return false;
        }

        bool relationChoiceOf(const std::string& word, cg::RelationChoice& out)
        {
            static const std::pair<const char*, cg::RelationChoice> words[] = {
                { "has-one-owned", cg::RelationChoice::HasOneOwned }, { "has-one-value", cg::RelationChoice::HasOneValue },
                { "has-many-owned", cg::RelationChoice::HasManyOwned }, { "has-many-value", cg::RelationChoice::HasManyValue },
                { "keyed", cg::RelationChoice::Keyed }, { "refers-one", cg::RelationChoice::RefersOne },
                { "refers-many", cg::RelationChoice::RefersMany }, { "shares", cg::RelationChoice::Shares },
                { "weak", cg::RelationChoice::Weak },
            };
            for (const auto& w : words) {
                if (word == w.first) {
                    out = w.second;
                    return true;
                }
            }
            return false;
        }

        bool planProjectEdit(const MemberEditRequest& request, const EditContext& context, std::shared_ptr<const classmodel::CodeIndex> index,
                             const classmodel::Type& type, const cg::MemberEditFiles& files, const cg::MemberTarget& member,
                             const CppClassEditBackend::FlagsProvider& flags, ClassEdit& edit, std::string& error)
        {
            if (index == nullptr) {
                error = "the project isn't indexed yet: it is needed to find every use";
                return false;
            }
            ProjectReading reading;
            reading.context = &context;
            reading.index = index;
            reading.texts[files.headerPath] = files.header;
            if (!files.sourcePath.empty()) {
                reading.texts[files.sourcePath] = files.source;
            }
            std::vector<Leftover> leftovers;
            std::string word;     // what a leftover still says
            std::string rowId;    // where the edit's diagnostics show
            std::size_t cap = CppClassEditBackend::kMaxCompileFiles;
            std::vector<std::string> alsoRead;
            cg::FileTexts texts;  // the texts afterwards (starting from what was read)

            if (request.op == MemberEditRequest::Op::Rename) {
                const std::string newName = trimmed(request.text);
                const bool isClass = request.memberId.empty();
                const std::string oldName = isClass ? type.name : member.name;
                std::vector<std::string> ids;
                std::set<std::string> renamed;
                if (isClass) {
                    ids.push_back(type.id);
                    for (const classmodel::Method& m : type.methods) {
                        if (m.name == type.name || m.name == "~" + type.name) {
                            ids.push_back(m.id);   // constructors and the destructor
                        }
                    }
                    // Another class of that name in the same scope.
                    const std::size_t colon = type.qualifiedName.rfind("::");
                    const std::string wanted = (colon == std::string::npos ? std::string() : type.qualifiedName.substr(0, colon + 2)) + newName;
                    for (const auto& entry : context.classes->types) {
                        if (entry.second->qualifiedName == wanted) {
                            error = "there is already a class " + wanted;
                            return false;
                        }
                    }
                    rowId = renamedId(type.id, oldName, newName);
                } else {
                    const classmodel::Method* method = methodOf(type, request.memberId);
                    if (method != nullptr && (method->name == type.name || method->name == "~" + type.name)) {
                        error = "rename the class to rename its constructors and destructor";
                        return false;
                    }
                    if (method != nullptr) {
                        for (const auto& member : virtualFamily(*context.classes, type, *method)) {
                            ids.push_back(member.second->id);
                        }
                    } else {
                        ids.push_back(request.memberId);
                    }
                    renamed.insert(ids.begin(), ids.end());
                    // The name taken in the class, its bases or the classes derived from it (a hidden or overriding
                    // member would change what the code calls).
                    std::vector<const classmodel::Type*> scope{ &type };
                    for (const std::string& id : type.baseIds) {
                        if (const classmodel::Type* b = context.classes->find(id)) {
                            scope.push_back(b);
                        }
                    }
                    for (const classmodel::Type* d : derivedFrom(*context.classes, type.id)) {
                        scope.push_back(d);
                    }
                    for (const classmodel::Type* t : scope) {
                        if (hasMember(*t, newName, renamed)) {
                            error = t == &type ? type.name + " already has a member named '" + newName + "'"
                                               : t->name + " already has a member named '" + newName + "' (" +
                                                     (std::find(type.baseIds.begin(), type.baseIds.end(), t->id) != type.baseIds.end()
                                                          ? "a base of " : "derived from ") +
                                                     type.name + ")";
                            return false;
                        }
                    }
                    rowId = type.id;
                }
                refreshFor(reading, ids);
                const std::vector<cg::NameSite> sites = sitesOf(reading, ids, true, true);
                const cg::ProjectEditResult result = cg::planRename(reading.texts, sites, oldName, newName);
                if (!result.ok) {
                    error = result.error;
                    return false;
                }
                texts = reading.texts;
                apply(texts, result);
                addLeftovers(leftovers, reading, result.unreached);
                for (const cg::NameSite& site : sites) {
                    alsoRead.push_back(site.file);   // a use it couldn't change (in a macro) breaks there
                }
                // Uses references can't see (through a template parameter): in the files that use the class or its
                // bases, or every indexed file for a class rename. Listed, not changed.
                std::vector<std::string> scanned;
                if (isClass) {
                    scanned = reading.index->files();
                } else {
                    std::vector<std::string> classIds{ type.id };
                    classIds.insert(classIds.end(), type.baseIds.begin(), type.baseIds.end());
                    for (const std::string& id : classIds) {
                        for (const classmodel::CodeReference& ref : reading.index->referencesTo(id)) {
                            scanned.push_back(ref.file);
                        }
                        for (const classmodel::CodeDeclaration& d : reading.index->declarationsOf(id)) {
                            scanned.push_back(d.file);
                        }
                    }
                    for (const cg::NameSite& site : sites) {
                        scanned.push_back(site.file);
                    }
                }
                std::sort(scanned.begin(), scanned.end());
                scanned.erase(std::unique(scanned.begin(), scanned.end()), scanned.end());
                if (scanned.size() > CppClassEditBackend::kMaxScannedFiles) {
                    scanned.resize(CppClassEditBackend::kMaxScannedFiles);
                }
                for (const std::string& file : scanned) {
                    reading.text(file);
                }
                addLeftovers(leftovers, reading, cg::uncoveredUses(reading.texts, scanned, sites, oldName));
                // Files the index doesn't read may use it too: listed, not changed.
                if (context.unindexedFiles) {
                    std::size_t listed = 0;
                    for (const std::string& file : context.unindexedFiles()) {
                        if (listed >= CppClassEditBackend::kMaxUnindexedListed) {
                            break;
                        }
                        if (reading.texts.count(file) != 0) {
                            continue;
                        }
                        std::ifstream in(fs::u8path(file), std::ios::binary);
                        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        for (const auto& at : wordIn(text, oldName, CppClassEditBackend::kMaxUnindexedListed - listed)) {
                            Leftover l;
                            l.file = file;
                            l.line = at.first;
                            l.column = at.second;
                            l.lineText = trimmed(lineAt(text, at.first));
                            l.message = "not renamed: " + fs::u8path(file).filename().u8string() + ":" + std::to_string(at.first) +
                                        " isn't in the index (it may use '" + oldName + "')";
                            leftovers.push_back(std::move(l));
                            ++listed;
                        }
                    }
                }
                word = oldName;
                cap = CppClassEditBackend::kMaxRenameCompileFiles;
                edit.label = "Rename " + oldName + " to " + newName;
            } else if (request.op == MemberEditRequest::Op::MoveNamespace) {
                // The class's block (or its own block) in its files, and `old::Name` written elsewhere.
                std::string newScope = trimmed(request.text);
                while (newScope.size() >= 2 && newScope.compare(0, 2, "::") == 0) {
                    newScope = newScope.substr(2);
                }
                const std::size_t colon = type.qualifiedName.rfind("::");
                const std::string oldScope = colon == std::string::npos ? std::string() : type.qualifiedName.substr(0, colon);
                const std::string wanted = newScope.empty() ? type.name : newScope + "::" + type.name;
                for (const auto& entry : context.classes->types) {
                    if (entry.second->qualifiedName == wanted && entry.second->id != type.id) {
                        error = (newScope.empty() ? std::string("The global namespace") : newScope) + " already has a class named " + type.name + ".";
                        return false;
                    }
                }
                std::vector<std::string> ids{ type.id };
                refreshFor(reading, ids);
                const std::vector<cg::NameSite> sites = sitesOf(reading, ids, true, true);
                texts = reading.texts;
                cg::MemberEditFiles now = files;
                const cg::MemberEditResult moved = cg::planMoveNamespace(now, type.name, oldScope, newScope);
                if (!moved.ok) {
                    error = moved.error;
                    return false;
                }
                texts[files.headerPath] = moved.header;
                if (!files.sourcePath.empty()) {
                    texts[files.sourcePath] = moved.source;
                }
                // Elsewhere: `old::Name` becomes `new::Name`; an unqualified use outside the old namespace is the
                // compile check's to report.
                if (!oldScope.empty()) {
                    std::map<std::string, std::vector<std::size_t>> byFile;
                    for (const cg::NameSite& site : sites) {
                        if (!sameFile(site.file, files.headerPath) && (files.sourcePath.empty() || !sameFile(site.file, files.sourcePath))) {
                            byFile[site.file].push_back(site.offset);
                        }
                        alsoRead.push_back(site.file);
                    }
                    std::vector<cg::Unreached> left;
                    for (auto& entry : byFile) {
                        const std::string text = texts.count(entry.first) != 0 ? texts[entry.first] : reading.text(entry.first);
                        const cg::MoveUsesResult moved = cg::moveUsesInFile(text, entry.second, type.name, oldScope, newScope);
                        texts[entry.first] = moved.text;
                        for (std::size_t at : moved.left) {
                            cg::Unreached u;
                            u.file = entry.first;
                            u.line = cg::lineOf(text, at);
                            const std::size_t lineStart = at == 0 ? std::string::npos : text.rfind('\n', at - 1);
                            u.column = at - (lineStart == std::string::npos ? 0 : lineStart + 1) + 1;
                            u.message = "not changed: " + fs::u8path(entry.first).filename().u8string() + ":" + std::to_string(u.line) +
                                        " names " + type.name + " through a 'using namespace " + oldScope + "' it doesn't hold: it needs " +
                                        (newScope.empty() ? type.name : newScope + "::" + type.name);
                            left.push_back(u);
                        }
                    }
                    addLeftovers(leftovers, reading, left);
                    word = type.name;
                }
                rowId = CppClassEditBackend::newClassId(newScope, type.name, std::string());
                edit.label = "Move " + type.name + " to " + (newScope.empty() ? std::string("the global namespace") : newScope);
            } else if (request.op == MemberEditRequest::Op::AddRelationship || request.op == MemberEditRequest::Op::AddBase) {
                const classmodel::Type* target = context.classes->find(request.nearClassId);
                if (target == nullptr) {
                    error = "the class to relate " + type.name + " to isn't in the class model";
                    return false;
                }
                texts = reading.texts;
                const std::string spelled = spelledFrom(type, *target);
                const cg::ClassTarget owner = classTarget(type);
                cg::MemberEditFiles now = files;
                rowId = type.id;
                if (request.op == MemberEditRequest::Op::AddBase) {
                    if (derivesFrom(*context.classes, *target, type)) {
                        error = target->name + " derives from " + type.name + ": " + type.name + " can't derive from it";
                        return false;
                    }
                    const cg::MemberEditResult r = cg::planAddBase(now, owner, spelled, toCodegen(request.access));
                    if (!r.ok) {
                        error = r.error;
                        return false;
                    }
                    texts[files.headerPath] = withHeadersFor(context, *index, type, files.headerPath, r.header, spelled, true);
                    edit.label = "Make " + type.name + " derive from " + target->name;
                } else {
                    cg::RelationChoice choice;
                    if (!relationChoiceOf(trimmed(request.text), choice)) {
                        error = "'" + request.text + "' isn't a kind of relationship";
                        return false;
                    }
                    const bool component = isComponent(*context.classes, *target);
                    const cg::RelationShape shape = cg::shapeForChoice(choice, spelled, trimmed(request.scope), component);
                    const std::string typeText = cg::relationType(shape);
                    const bool many = shape.count == cg::Count::Many || shape.count == cg::Count::Keyed;
                    const std::string name = trimmed(request.text2).empty() ? cg::relationFieldName(spelled, many) : trimmed(request.text2);
                    const std::string problem = cg::identifierProblem(name);
                    if (!problem.empty()) {
                        error = problem;
                        return false;
                    }
                    const bool pointer = !many && typeText.back() == '*';
                    // A newui component it owns: made with createOwned, in the constructor when the class defines one.
                    const bool created = component && shape.ownership == cg::Ownership::Unique && !many;
                    const classmodel::Method* constructor = nullptr;
                    for (const classmodel::Method& m : type.methods) {
                        if (m.name == type.name && m.definition && !files.sourcePath.empty() && sameFile(m.definition->file, files.sourcePath) &&
                            constructor == nullptr) {
                            constructor = &m;
                        }
                    }
                    const std::string make = "createOwned<" + spelled + ">()";
                    const std::string initializer = created && constructor == nullptr ? " = " + make : (pointer ? " = nullptr" : "");
                    const cg::MemberEditResult r = cg::planAddField(now, owner, toCodegen(request.access), typeText + " " + name + initializer);
                    if (!r.ok) {
                        error = r.error;
                        return false;
                    }
                    texts[files.headerPath] = withHeadersFor(context, *index, type, files.headerPath, r.header, typeText, false);
                    if (created && constructor != nullptr) {
                        std::string& source = texts[files.sourcePath];
                        const cg::FunctionDefinition def = cg::findDefinition(source, type.name, constructor->definition->line);
                        if (def.found) {
                            const std::size_t lineEnd = source.find('\n', def.bodyOpen);
                            const std::string nl = cg::newlineOf(source);
                            const std::size_t at = lineEnd == std::string::npos ? source.size() : lineEnd + 1;
                            source.insert(at, "    " + name + " = " + make + ";" + nl);
                        }
                    }
                    static const char* const words[] = { "has one, owned", "has one, by value", "has many, owned", "has many, by value",
                                                         "keyed", "refers to one", "refers to many", "shares", "weak", "" };
                    edit.label = "Add " + name + " to " + type.name + " (" + words[static_cast<int>(choice)] + ")";
                }
            } else if (request.op == MemberEditRequest::Op::TransferMember) {
                const classmodel::Type* target = context.classes->find(request.nearClassId);
                if (target == nullptr || target->id == type.id) {
                    error = "drop it on another class";
                    return false;
                }
                const std::string how = trimmed(request.text);
                if (how == "pull" && !derivesFrom(*context.classes, type, *target)) {
                    error = type.name + " doesn't derive from " + target->name + ": nothing to pull up to";
                    return false;
                }
                if (how == "push" && !derivesFrom(*context.classes, *target, type)) {
                    error = target->name + " doesn't derive from " + type.name + ": nothing to push down to";
                    return false;
                }
                if (how != "pull" && how != "push" && how != "move" && how != "copy") {
                    error = "'" + how + "' isn't a way to move a member";
                    return false;
                }
                texts = reading.texts;
                const cg::MemberCopy copy = cg::copyOfMember(files, member);
                if (!copy.ok) {
                    error = copy.error;
                    return false;
                }
                const auto filesNow = [&texts, &reading](const std::string& headerPath, const std::string& sourcePath) {
                    cg::MemberEditFiles f;
                    f.headerPath = headerPath;
                    f.header = texts.count(headerPath) != 0 ? texts[headerPath] : reading.text(headerPath);
                    f.sourcePath = sourcePath;
                    if (!sourcePath.empty()) {
                        f.source = texts.count(sourcePath) != 0 ? texts[sourcePath] : reading.text(sourcePath);
                    }
                    return f;
                };
                const auto keep = [&texts](const cg::MemberEditFiles& f, const cg::MemberEditResult& r) {
                    texts[f.headerPath] = r.header;
                    if (!f.sourcePath.empty()) {
                        texts[f.sourcePath] = r.source;
                    }
                };
                if (how == "move") {
                    std::string via;
                    bool arrow = false;
                    const std::string declaration = trimmed(request.text2);
                    if (!declaration.empty()) {
                        // The relationship the move adds: the field, then its uses through it.
                        std::size_t nameBegin = declaration.size();
                        while (nameBegin > 0 && (std::isalnum(static_cast<unsigned char>(declaration[nameBegin - 1])) != 0 ||
                                                 declaration[nameBegin - 1] == '_')) {
                            --nameBegin;
                        }
                        via = declaration.substr(nameBegin);
                        const std::string fieldType = trimmed(declaration.substr(0, nameBegin));
                        arrow = cg::arrowType(fieldType);
                        cg::MemberEditFiles f = filesNow(files.headerPath, files.sourcePath);
                        const cg::MemberEditResult added = cg::planAddField(f, classTarget(type), cg::MemberAccess::Private,
                                                                            declaration + (fieldType.back() == '*' ? " = nullptr" : ""));
                        if (!added.ok) {
                            error = added.error;
                            return false;
                        }
                        cg::MemberEditResult withHeaders = added;
                        withHeaders.header = withHeadersFor(context, *index, type, files.headerPath, added.header, fieldType, false);
                        keep(f, withHeaders);
                    } else {
                        // A field holding one of the target (by the rule table's reading, else by its type).
                        for (const classmodel::Field& field : type.fields) {
                            cg::MemberTarget ft;
                            if (!via.empty() || field.isStatic || !memberTarget(type, field.id, files.sourcePath, ft)) {
                                continue;
                            }
                            const std::string fieldType = cg::fieldTypeOf(files.header, ft);
                            const classmodel::Classification& c = field.classification;
                            cg::RelationShape shape;
                            const bool classified = c.role == classmodel::Classification::Role::Relation && c.targetId == target->id &&
                                                    (c.multiplicity == classmodel::Multiplicity::One || c.multiplicity == classmodel::Multiplicity::Optional);
                            const bool typed = cg::relationShapeOf(fieldType, shape) && (shape.count == cg::Count::One || shape.count == cg::Count::Optional) &&
                                               shape.ownership != cg::Ownership::Weak &&
                                               (shape.target == target->name || shape.target == target->qualifiedName || shape.target == spelledFrom(type, *target));
                            if (classified || typed) {
                                via = field.name;
                                arrow = cg::arrowType(fieldType);
                            }
                        }
                    }
                    if (via.empty()) {
                        error = "no field of " + type.name + " reaches " + target->name + ": choose a relationship to add";
                        return false;
                    }
                    if (via == member.name) {
                        error = "the field to reach " + target->name + " through can't be '" + member.name + "' itself";
                        return false;
                    }
                    refreshFor(reading, { request.memberId });
                    const std::vector<cg::NameSite> uses = sitesOf(reading, { request.memberId }, false, true);
                    for (const cg::NameSite& use : uses) {
                        alsoRead.push_back(use.file);
                        if (texts.count(use.file) == 0) {
                            texts[use.file] = reading.text(use.file);
                        }
                    }
                    const cg::ProjectEditResult through = cg::planUsesThrough(texts, uses, member.name, via, arrow);
                    apply(texts, through);
                    addLeftovers(leftovers, reading, through.unreached);
                }
                if (how != "copy") {
                    cg::MemberEditFiles f = filesNow(files.headerPath, files.sourcePath);
                    const cg::MemberEditResult removed = cg::planDeleteMember(f, member);
                    if (!removed.ok) {
                        error = removed.error;
                        return false;
                    }
                    keep(f, removed);
                }
                cg::MemberEditFiles to = filesNow(headerOf(*target), CppClassEditBackend::sourceFileOf(*target, context));
                cg::MemberCopy put = copy;
                if (how == "copy") {
                    put.definitionHead.clear();
                    put.definitionTail.clear();
                }
                const cg::MemberEditResult placed = cg::planPutMember(to, classTarget(*target), put, placeIn(*target, to.sourcePath));
                if (!placed.ok) {
                    error = placed.error;
                    return false;
                }
                // What the member's declaration names comes with it to the target's header.
                cg::MemberEditResult withNeeds = placed;
                withNeeds.header = withHeadersFor(context, *index, *target, to.headerPath, placed.header, cg::memberDeclaration(files.header, member), false);
                keep(to, withNeeds);
                alsoRead.push_back(to.headerPath);
                word = member.name;
                rowId = target->id;
                edit.label = (how == "pull" ? "Pull " + member.name + " up to " : how == "push" ? "Push " + member.name + " down to "
                              : how == "move" ? "Move " + member.name + " to " : "Copy " + member.name + " to ") + target->name;
            } else if (request.op == MemberEditRequest::Op::FieldType) {
                const std::string newType = trimmed(request.text);
                const std::string oldType = cg::fieldTypeOf(files.header, member);
                if (oldType.empty()) {
                    error = "the type of '" + member.name + "' wasn't found";
                    return false;
                }
                refreshFor(reading, { request.memberId });
                // The class's own .cpp read again: a field added since it was last read has no uses there yet.
                if (!files.sourcePath.empty() && context.reindex) {
                    if (std::shared_ptr<const classmodel::CodeIndex> fresh = context.reindex(files.sourcePath, reading.text(files.sourcePath))) {
                        reading.index = fresh;
                    }
                }
                texts = reading.texts;
                std::vector<cg::NameSite> uses = sitesOf(reading, { request.memberId }, false, true);
                // In the class's own files, a use the index hasn't linked yet (a field added since they were read) counts.
                std::vector<std::string> own{ files.headerPath };
                if (!files.sourcePath.empty()) {
                    own.push_back(files.sourcePath);
                }
                for (const cg::Unreached& u : cg::uncoveredUses(reading.texts, own, uses, member.name)) {
                    if (u.message.find("(in a template?)") == std::string::npos) {
                        continue;
                    }
                    cg::NameSite s;
                    s.file = u.file;
                    s.line = u.line;
                    s.column = u.column;
                    s.offset = cg::offsetOf(reading.texts[u.file], u.line, u.column);
                    if (s.offset != std::string::npos) {
                        uses.push_back(s);
                    }
                }
                for (const cg::NameSite& use : uses) {
                    alsoRead.push_back(use.file);
                }
                texts = reading.texts;
                const cg::ProjectEditResult access = cg::planOwnershipUses(reading.texts, uses, member.name, oldType, newType, request.removeDeletes);
                apply(texts, access);
                addLeftovers(leftovers, reading, access.unreached);
                // shares -> weak: something else must hold the object.
                cg::RelationShape was;
                cg::RelationShape becomes;
                if (cg::relationShapeOf(oldType, was) && cg::relationShapeOf(newType, becomes) && becomes.ownership == cg::Ownership::Weak &&
                    was.ownership != cg::Ownership::Weak) {
                    const classmodel::Field* field = fieldOf(type, request.memberId);
                    const std::string targetId = field != nullptr ? field->classification.targetId : std::string();
                    bool held = false;
                    for (const auto& entry : context.classes->types) {
                        for (const classmodel::Field& f : entry.second->fields) {
                            held = held || (f.id != request.memberId && f.classification.targetId == targetId && !targetId.empty() &&
                                            f.classification.kind == classmodel::RelationKind::Shares);
                        }
                    }
                    if (!held) {
                        cg::Unreached u;
                        u.file = files.headerPath;
                        u.line = member.line;
                        u.column = 1;
                        u.message = "nothing else holds a shared_ptr to what '" + member.name + "' points at: it is gone as soon as it is made";
                        addLeftovers(leftovers, reading, { u });
                    }
                }
                cg::MemberEditFiles now = files;
                now.header = texts[files.headerPath];
                const cg::MemberEditResult declared = cg::planFieldType(now, member, newType);
                if (!declared.ok) {
                    error = declared.error;
                    return false;
                }
                texts[files.headerPath] = withHeadersFor(context, *index, type, files.headerPath, declared.header, newType, false);
                word = std::string();
                rowId = request.memberId;
                edit.label = "Make " + member.name + " " + newType;
            } else {
                const classmodel::Method* method = methodOf(type, request.memberId);
                if (method == nullptr) {
                    error = "'" + member.name + "' is not a method";
                    return false;
                }
                const auto family = virtualFamily(*context.classes, type, *method);
                std::vector<std::string> ids;
                for (const auto& m : family) {
                    ids.push_back(m.second->id);
                }
                refreshFor(reading, ids);
                const std::vector<cg::NameSite> calls = sitesOf(reading, ids, false, true);
                std::vector<cg::CallArgument> arguments;
                std::vector<cg::SignatureParameter> parameters;
                for (const MemberEditParameter& p : request.parameters) {
                    cg::CallArgument a;
                    a.from = p.from;
                    a.value = p.from < 0 ? trimmed(p.valueAtCalls) : std::string();
                    if (p.from < 0 && a.value.empty() && trimmed(p.defaultValue).empty() && !request.callsMayFail) {
                        error = "the new parameter '" + trimmed(p.declaration) + "' needs a default value or a value to pass at the calls";
                        return false;
                    }
                    arguments.push_back(a);
                    cg::SignatureParameter sp;
                    sp.from = p.from;
                    sp.declaration = p.declaration;
                    sp.defaultValue = p.defaultValue;
                    parameters.push_back(sp);
                }
                const cg::ProjectEditResult called = cg::planCallSites(reading.texts, calls, member.name, arguments);
                texts = reading.texts;
                apply(texts, called);
                addLeftovers(leftovers, reading, called.unreached);
                // The declarations and definitions: this method's and its overrides', each in its own class's files.
                for (const auto& m : family) {
                    cg::MemberEditFiles f;
                    f.headerPath = headerOf(*m.first);
                    f.sourcePath = CppClassEditBackend::sourceFileOf(*m.first, context);
                    f.header = texts.count(f.headerPath) != 0 ? texts[f.headerPath] : reading.text(f.headerPath);
                    if (!f.sourcePath.empty()) {
                        f.source = texts.count(f.sourcePath) != 0 ? texts[f.sourcePath] : reading.text(f.sourcePath);
                    }
                    cg::MemberTarget target;
                    memberTarget(*m.first, m.second->id, f.sourcePath, target);
                    const cg::MemberEditResult declared = cg::planSignature(f, target, parameters);
                    if (!declared.ok) {
                        error = m.first == &type ? declared.error : m.first->name + "::" + m.second->name + ": " + declared.error;
                        return false;
                    }
                    texts[f.headerPath] = declared.header;
                    if (!f.sourcePath.empty()) {
                        texts[f.sourcePath] = declared.source;
                    }
                }
                for (const cg::NameSite& call : calls) {
                    alsoRead.push_back(call.file);
                }
                word = member.name;
                rowId = type.id;   // the method's id names its parameters: it changes
                edit.label = "Change the signature of " + member.name;
            }

            std::vector<cg::FileText> changed;
            for (const auto& entry : texts) {
                reading.text(entry.first);
            }
            fill(edit, reading.texts, texts, changed);
            if (edit.files.empty()) {
                error = "nothing to change";
                return false;
            }
            edit.subjects = { type.id };
            if (!leftovers.empty()) {
                edit.ownChecks.push_back([leftovers, word, rowId](const EditCheckInput& input) {
                    return leftoverCheck(leftovers, word, rowId, input);
                });
                for (const Leftover& l : leftovers) {
                    edit.reads.push_back(wide(l.file));
                }
            }
            const Subject subject = projectSubject(type, request.memberId, rowId, changed, alsoRead, flags, cap);
            edit.ownChecks.push_back([subject](const EditCheckInput& input) { return compileCheck(subject, input, {}); });
            for (const std::string& file : subject.compileFiles) {
                edit.reads.push_back(wide(file));
            }
            return true;
        }
    }

    void addCppRenameChecks(ClassEdit& edit, const CppRenameToCheck& rename)
    {
        ProjectReading reading;
        reading.texts = rename.texts;
        std::vector<Leftover> leftovers;
        for (const cg::Unreached& left : rename.leftovers) {
            if (reading.texts.count(left.file) != 0) {
                addLeftovers(leftovers, reading, { left });
            }
        }
        if (!leftovers.empty()) {
            edit.ownChecks.push_back([leftovers, word = rename.oldName](const EditCheckInput& input) {
                return leftoverCheck(leftovers, word, std::string(), input);
            });
            for (const Leftover& l : leftovers) {
                edit.reads.push_back(wide(l.file));
            }
        }
        classmodel::Type target;   // only where it is matters
        target.decl.file = rename.nearFile;
        const Subject subject = projectSubject(target, std::string(), std::string(), rename.changed, rename.alsoCompiled, rename.flags,
                                               CppClassEditBackend::kMaxRenameCompileFiles);
        edit.ownChecks.push_back([subject](const EditCheckInput& input) { return compileCheck(subject, input, {}); });
        for (const std::string& file : subject.compileFiles) {
            edit.reads.push_back(wide(file));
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
            if (sameFile(candidate.generic_u8string(), header)) {
                continue;   // a class defined in a .cpp: that file is its header
            }
            if (fs::exists(candidate, ignored) || (context.textOf && !context.textOf(candidate.wstring()).empty())) {
                return candidate.generic_u8string();
            }
        }
        // include/geo/box.h with src/geo/box.cpp.
        std::string mirrored = fs::u8path(header).replace_extension(".cpp").generic_u8string();
        const std::size_t include = newui::toLowerCase(mirrored).rfind("/include/");
        if (include != std::string::npos) {
            mirrored.replace(include, 9, "/src/");
            std::error_code ignored;
            if (fs::exists(fs::u8path(mirrored), ignored) || (context.textOf && !context.textOf(wide(mirrored)).empty())) {
                return mirrored;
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

    std::string CppClassEditBackend::memberText(const std::string& classId, const std::string& memberId, MemberText what,
                                                const EditContext& context) const
    {
        const classmodel::Type* type = context.classes != nullptr ? context.classes->find(classId) : nullptr;
        cg::MemberTarget target;
        if (type == nullptr || !context.textOf || !memberTarget(*type, memberId, std::string(), target)) {
            return std::string();
        }
        const std::string header = context.textOf(wide(headerOf(*type)));
        switch (what) {
            case MemberText::Comment: return cg::docCommentOf(header, target);
            case MemberText::FieldType: return cg::fieldTypeOf(header, target);
            case MemberText::ReturnType: return cg::returnTypeOf(header, target);
            case MemberText::TemplateHead: return cg::memberTemplateHeadOf(header, target);
            case MemberText::Parameters: {
                std::string out;
                for (const std::string& p : cg::parametersOf(header, target)) {
                    out += (out.empty() ? "" : "\n") + p;
                }
                return out;
            }
        }
        return std::string();
    }

    namespace
    {
        // How near `file` is to `header`: the same folder first, then the most path in common.
        std::pair<int, std::size_t> fileDistance(const std::string& header, const std::string& file)
        {
            const std::string a = key(header);
            const std::string b = key(file);
            std::size_t common = 0;
            while (common < a.size() && common < b.size() && a[common] == b[common]) {
                ++common;
            }
            const bool sameFolder = key(fs::u8path(header).parent_path().u8string()) == key(fs::u8path(file).parent_path().u8string());
            return { sameFolder ? 0 : 1, ~common };
        }

        bool compiles(const MemberEditRequest& request)
        {
            if (request.op == MemberEditRequest::Op::Delete) {
                return true;
            }
            if (request.op != MemberEditRequest::Op::Toggle) {
                return false;
            }
            return (request.toggle == MemberEditRequest::Toggle::Const && !request.on) ||
                   (request.toggle == MemberEditRequest::Toggle::Static && request.on) ||
                   (request.toggle == MemberEditRequest::Toggle::Pure && request.on);
        }

        // Everything the checks of `request` need, read now (before the edit); false when the member isn't in the class.
        bool makeSubject(const MemberEditRequest& request, const EditContext& context,
                         const CppClassEditBackend::FlagsProvider& flags, Subject& s)
        {
            const classmodel::Type* type = context.classes != nullptr ? context.classes->find(request.classId) : nullptr;
            if (type == nullptr) {
                return false;
            }
            s.classId = type->id;
            s.className = type->name;
            s.qualifiedName = type->qualifiedName;
            s.header = headerOf(*type);
            s.memberId = request.memberId;
            const std::string source = CppClassEditBackend::sourceFileOf(*type, context);
            if (!memberTarget(*type, request.memberId, source, s.target)) {
                return false;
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
            s.deleted = request.op == MemberEditRequest::Op::Delete;
            if (!compiles(request) || context.index == nullptr) {
                return true;
            }
            // The uses, outside the member's own declaration and definition.
            const std::vector<classmodel::CodeDeclaration> own = context.index->declarationsOf(request.memberId);
            std::vector<std::string> useFiles;
            for (const classmodel::CodeReference& ref : context.index->referencesTo(request.memberId)) {
                bool inside = false;
                for (const classmodel::CodeDeclaration& d : own) {
                    inside = inside || (sameFile(d.file, ref.file) && d.startOffset <= ref.offset && ref.offset < d.endOffset);
                }
                if (inside) {
                    continue;
                }
                bool known = false;
                for (const std::string& f : useFiles) {
                    known = known || sameFile(f, ref.file);
                }
                if (!known) {
                    useFiles.push_back(ref.file);
                }
                if (s.deleted) {
                    Use u;
                    u.file = ref.file;
                    u.line = ref.line;
                    u.lineText = context.textOf ? trimmed(lineAt(context.textOf(wide(ref.file)), ref.line)) : std::string();
                    u.where = context.index->enclosing(ref.file, ref.offset).qualifiedName;
                    s.uses.push_back(std::move(u));
                }
            }
            // = 0 breaks code that creates the class (`new Shape`): the files that name the class too.
            if (request.op == MemberEditRequest::Op::Toggle && request.toggle == MemberEditRequest::Toggle::Pure) {
                for (const classmodel::CodeReference& ref : context.index->referencesTo(request.classId)) {
                    bool known = false;
                    for (const std::string& f : useFiles) {
                        known = known || sameFile(f, ref.file);
                    }
                    if (!known) {
                        useFiles.push_back(ref.file);
                    }
                }
            }
            // What the compile check parses: the source file, the uses' files nearest first, the header; capped.
            std::vector<std::string> others;
            for (const std::string& f : useFiles) {
                if (!sameFile(f, s.header) && !sameFile(f, source)) {
                    others.push_back(f);
                }
            }
            std::stable_sort(others.begin(), others.end(), [&s](const std::string& a, const std::string& b) {
                return fileDistance(s.header, a) < fileDistance(s.header, b);
            });
            std::vector<std::string> all;
            if (!source.empty()) {
                all.push_back(source);
            }
            all.insert(all.end(), others.begin(), others.end());
            s.compileCandidates = all.size() + 1;
            if (all.size() + 1 > CppClassEditBackend::kMaxCompileFiles) {
                all.resize(CppClassEditBackend::kMaxCompileFiles - 1);
            }
            all.push_back(s.header);
            s.compileFiles = std::move(all);
            if (context.textOf) {
                s.textsBefore[key(s.header)] = context.textOf(wide(s.header));
                if (!source.empty()) {
                    s.textsBefore[key(source)] = context.textOf(wide(source));
                }
            }
            s.flags = flags;
            s.baseline = std::make_shared<CompileBaseline>();
            return true;
        }

        std::vector<EditCheck> checksOf(const MemberEditRequest& request, const Subject& s)
        {
            std::vector<EditCheck> checks;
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
            case MemberEditRequest::Op::Delete:
                checks.push_back([s](const EditCheckInput& input) { return deleteCheck(s, input); });
                break;
            default:
                break;
            }
            if (!s.compileFiles.empty()) {
                // The compile's errors where the delete check already reports a use are left to it.
                checks.push_back([s](const EditCheckInput& input) {
                    std::set<std::pair<std::string, std::size_t>> skip;
                    if (s.deleted) {
                        for (const EditDiagnostic& d : deleteCheck(s, input)) {
                            skip.insert({ key(newui::wideToUtf8(d.path)), d.line });
                        }
                    }
                    return compileCheck(s, input, skip);
                });
            }
            return checks;
        }
    }

    std::vector<EditCheck> CppClassEditBackend::checksFor(const MemberEditRequest& request, const EditContext& context) const
    {
        Subject s;
        if (!makeSubject(request, context, flags_, s)) {
            return {};
        }
        return checksOf(request, s);
    }

    std::string CppClassEditBackend::crossCheck(const classmodel::Type& type, const std::string& header, const std::string& headerText,
                                                const classmodel::CodeIndex* index)
    {
        if (index == nullptr || !index->readText(header, headerText)) {
            return std::string();
        }
        const cg::ClassBody body = cg::scanClass(headerText, type.name, type.definition ? type.definition->line : type.decl.line);
        if (!body.found) {
            return std::string();   // the planners refuse on their own
        }
        auto refuse = [&type](std::size_t line) {
            return "can't edit " + type.name + " safely: the class body didn't read as the index says, near line " + std::to_string(line);
        };
        for (const classmodel::CodeDeclaration& d : index->declarationsIn(header)) {
            if (d.parentId != type.id || d.endOffset <= d.startOffset || d.startOffset < body.open || d.endOffset > body.close) {
                continue;   // another class's, or written outside the body
            }
            const bool member = d.kind == classmodel::DeclarationKind::Field || d.kind == classmodel::DeclarationKind::Method;
            const bool nested = d.kind == classmodel::DeclarationKind::Type;
            if (!member && !nested) {
                continue;
            }
            if (member) {
                const classmodel::Field* f = fieldOf(type, d.id);
                const classmodel::Method* m = methodOf(type, d.id);
                const classmodel::Origin origin = f != nullptr ? f->origin : m != nullptr ? m->origin : classmodel::Origin::Source;
                if (origin != classmodel::Origin::Source) {
                    continue;   // from a macro or an #if branch: the scanner doesn't claim to know it
                }
            }
            // The scanner's item that holds the index's extent.
            const cg::ClassItem* holder = nullptr;
            for (const cg::ClassItem& item : body.items) {
                if (item.kind != cg::ClassItem::Kind::Access && item.kind != cg::ClassItem::Kind::Directive && item.start <= d.startOffset &&
                    d.endOffset <= item.end) {
                    holder = &item;
                }
            }
            if (nested) {
                if (holder == nullptr || holder->kind != cg::ClassItem::Kind::Other) {
                    return refuse(d.line);
                }
                continue;
            }
            const bool isMethod = d.kind == classmodel::DeclarationKind::Method;
            const int found = body.find(d.name, d.line, isMethod);
            if (found < 0) {
                // Unknown to the scanner: fine unless it read the member as part of another one.
                if (holder != nullptr && (holder->kind == cg::ClassItem::Kind::Field || holder->kind == cg::ClassItem::Kind::Method)) {
                    bool named = false;
                    for (const std::string& n : holder->names) {
                        named = named || n == d.name;
                    }
                    if (!named && holder->name != d.name) {
                        return refuse(d.line);
                    }
                }
                continue;
            }
            const cg::ClassItem& item = body.items[static_cast<std::size_t>(found)];
            if (&item != holder && !(holder != nullptr && holder->start == item.start)) {
                return refuse(d.line);
            }
            if (item.line != d.line && d.line != 0) {
                bool named = false;
                for (const std::string& n : item.names) {
                    named = named || n == d.name;
                }
                if (!named) {
                    return refuse(d.line);
                }
            }
        }
        return std::string();
    }

    // --- CL-3d: new classes, templates, files in and out of the build ---------------------------------------------------

    namespace
    {
        std::string absoluteIn(const cmakemodel::Model& model, const std::string& path)
        {
            fs::path p = fs::u8path(path);
            if (p.is_relative()) {
                p = fs::u8path(model.sourceDir) / p;
            }
            return p.lexically_normal().generic_u8string();
        }

        // The target building a file in `path`'s folder (else in the nearest folder above it); "" when none.
        std::string targetNear(const cmakemodel::Model& model, const std::string& path)
        {
            fs::path folder = fs::u8path(path).parent_path();
            for (int up = 0; up < 8 && !folder.empty(); ++up) {
                for (const cmakemodel::Target& t : model.targets) {
                    for (const cmakemodel::SourceFile& s : t.sources) {
                        if (!s.via.empty() || s.generated) {
                            continue;
                        }
                        if (sameFile(fs::u8path(absoluteIn(model, s.path)).parent_path().generic_u8string(), folder.generic_u8string()) &&
                            isSourceFile(s.path)) {
                            return t.name;
                        }
                    }
                }
                const fs::path parent = folder.parent_path();
                if (parent == folder) {
                    break;
                }
                folder = parent;
            }
            return std::string();
        }

        cmakemodel::ReadText cmakeReader(const EditContext& context)
        {
            return [&context](const fs::path& p) -> std::optional<std::wstring> {
                const std::string text = context.textOf(p.wstring());
                if (text.empty()) {
                    return std::nullopt;
                }
                return newui::utf8ToWide(text);
            };
        }

        // The CMake file's edit as a ClassEditFile (UTF-8 bytes against its text now).
        void addCMakeFile(const EditContext& context, const cmakemodel::FileEditPlan& plan, ClassEdit& edit)
        {
            const std::string before = context.textOf(plan.file.wstring());
            std::wstring text = newui::utf8ToWide(before);
            cmakemodel::applyEdits(text, plan.plan.edits);
            const cg::TextReplacement r = cg::replacementBetween(before, newui::wideToUtf8(text));
            ClassEditFile file;
            file.path = plan.file.wstring();
            file.edits.push_back(ByteEdit{ r.offset, r.length, r.text });
            edit.files.push_back(std::move(file));
        }

        // `source` listed in `target`; false and `error` when CMake can't take it (CMakeEditService's refusals).
        bool addToBuild(const EditContext& context, const std::string& target, const std::string& source, ClassEdit& edit, std::string& error)
        {
            if (context.cmake == nullptr) {
                return true;   // no CMake project: nothing lists sources
            }
            if (target.empty()) {
                error = "no CMake target builds the files beside " + fs::u8path(source).filename().u8string();
                return false;
            }
            const cmakemodel::FileEditPlan plan = cmakemodel::planAddSource(*context.cmake, target, fs::u8path(source), cmakeReader(context));
            if (plan.plan.status == cmakemodel::EditStatus::Refused) {
                error = "CMake: " + newui::wideToUtf8(plan.plan.reason);
                return false;
            }
            if (plan.plan.status == cmakemodel::EditStatus::Changed) {
                addCMakeFile(context, plan, edit);
            }
            return true;
        }

        // `source` taken out of whichever target lists it (none: nothing to do).
        bool removeFromBuild(const EditContext& context, const std::string& source, ClassEdit& edit, std::string& error)
        {
            if (context.cmake == nullptr) {
                return true;
            }
            for (const cmakemodel::Target& t : context.cmake->targets) {
                if (t.type == cmakemodel::TargetType::Utility || t.kind == cmakemodel::ProductKind::Generated) {
                    continue;
                }
                const cmakemodel::FileEditPlan plan = cmakemodel::planRemoveSource(*context.cmake, t.name, fs::u8path(source), cmakeReader(context));
                if (plan.plan.status == cmakemodel::EditStatus::Changed) {
                    addCMakeFile(context, plan, edit);
                    return true;
                }
            }
            (void)error;
            return true;
        }

        // `oldSource` renamed `newSource` in whichever target lists it, as one edit of its CMake file.
        bool renameInBuild(const EditContext& context, const std::string& oldSource, const std::string& newSource, ClassEdit& edit, std::string& error)
        {
            if (context.cmake == nullptr) {
                return true;
            }
            const cmakemodel::ReadText read = cmakeReader(context);
            for (const cmakemodel::Target& t : context.cmake->targets) {
                if (t.type == cmakemodel::TargetType::Utility || t.kind == cmakemodel::ProductKind::Generated) {
                    continue;
                }
                const cmakemodel::FileEditPlan removed = cmakemodel::planRemoveSource(*context.cmake, t.name, fs::u8path(oldSource), read);
                if (removed.plan.status != cmakemodel::EditStatus::Changed) {
                    continue;
                }
                const std::string before = context.textOf(removed.file.wstring());
                std::wstring text = newui::utf8ToWide(before);
                cmakemodel::applyEdits(text, removed.plan.edits);
                const fs::path cmakeFile = removed.file;
                const cmakemodel::ReadText readRemoved = [&](const fs::path& p) -> std::optional<std::wstring> {
                    return p == cmakeFile ? std::optional<std::wstring>(text) : read(p);
                };
                const cmakemodel::FileEditPlan added = cmakemodel::planAddSource(*context.cmake, t.name, fs::u8path(newSource), readRemoved);
                if (added.plan.status == cmakemodel::EditStatus::Refused) {
                    error = "CMake: " + newui::wideToUtf8(added.plan.reason);
                    return false;
                }
                if (added.plan.status == cmakemodel::EditStatus::Changed) {
                    cmakemodel::applyEdits(text, added.plan.edits);
                }
                const cg::TextReplacement r = cg::replacementBetween(before, newui::wideToUtf8(text));
                ClassEditFile file;
                file.path = cmakeFile.wstring();
                file.edits.push_back(ByteEdit{ r.offset, r.length, r.text });
                edit.files.push_back(std::move(file));
                return true;
            }
            (void)error;
            return true;
        }

        std::string scopeOf(const std::string& qualifiedName)
        {
            const std::size_t colon = qualifiedName.rfind("::");
            return colon == std::string::npos ? std::string() : qualifiedName.substr(0, colon);
        }

        // How `source` should include `header`: as the neighbour's .cpp includes its own header (its folder prefix kept),
        // else relative to the .cpp.
        std::string includeFor(const EditContext& context, const std::string& header, const std::string& source,
                               const std::string& neighbourHeader, const std::string& neighbourSource)
        {
            if (!neighbourSource.empty()) {
                const std::string text = context.textOf(wide(neighbourSource));
                const std::string own = fs::u8path(neighbourHeader).filename().u8string();
                for (std::size_t at = text.find("#include \""); at != std::string::npos; at = text.find("#include \"", at + 1)) {
                    const std::size_t open = at + 10;
                    const std::size_t close = text.find('"', open);
                    if (close == std::string::npos) {
                        break;
                    }
                    const std::string spelled = text.substr(open, close - open);
                    const std::size_t slash = spelled.rfind('/');
                    if ((slash == std::string::npos ? spelled : spelled.substr(slash + 1)) == own &&
                        fs::u8path(header).parent_path() == fs::u8path(neighbourHeader).parent_path()) {
                        return (slash == std::string::npos ? std::string() : spelled.substr(0, slash + 1)) +
                               fs::u8path(header).filename().u8string();
                    }
                }
            }
            return spelledInclude(source, header);
        }

        bool validScope(const std::string& scope)
        {
            if (scope.empty()) {
                return true;
            }
            std::size_t from = 0;
            while (true) {
                const std::size_t colon = scope.find("::", from);
                const std::string part = scope.substr(from, colon == std::string::npos ? std::string::npos : colon - from);
                if (!cg::isCppIdentifier(part)) {
                    return false;
                }
                if (colon == std::string::npos) {
                    return true;
                }
                from = colon + 2;
            }
        }

        // The files of a planner's result: a changed text is an edit, an emptied .cpp is deleted and taken out of the build.
        bool addResult(const EditContext& context, const cg::MemberEditFiles& files, const cg::MemberEditResult& result, bool sourceIsNew,
                       ClassEdit& edit, std::string& error)
        {
            auto addFile = [&edit](const std::string& path, const std::string& before, const std::string& after, ClassEditFile::Kind kind) {
                const cg::TextReplacement r = cg::replacementBetween(before, after);
                ClassEditFile file;
                file.path = wide(path);
                file.kind = kind;
                if (kind != ClassEditFile::Kind::Remove) {
                    file.edits.push_back(ByteEdit{ r.offset, r.length, r.text });
                }
                edit.files.push_back(std::move(file));
            };
            if (result.headerChanged) {
                addFile(files.headerPath, files.header, result.header, ClassEditFile::Kind::Edit);
            }
            if (result.sourceEmptied && !files.sourcePath.empty()) {
                addFile(files.sourcePath, files.source, std::string(), ClassEditFile::Kind::Remove);
                return removeFromBuild(context, files.sourcePath, edit, error);
            }
            if (result.sourceChanged) {
                addFile(files.sourcePath, sourceIsNew ? std::string() : files.source, result.source,
                        sourceIsNew ? ClassEditFile::Kind::Create : ClassEditFile::Kind::Edit);
            }
            return true;
        }

        // Folds a later header/source text into an edit planned on the files' text before (one replacement per file).
        void replaceTexts(ClassEdit& edit, const cg::MemberEditFiles& before, const cg::MemberEditResult& after)
        {
            const auto set = [&edit](const std::string& path, const std::string& from, const std::string& to) {
                for (auto it = edit.files.begin(); it != edit.files.end(); ++it) {
                    if (sameFile(newui::wideToUtf8(it->path), path)) {
                        edit.files.erase(it);
                        break;
                    }
                }
                if (from == to) {
                    return;
                }
                const cg::TextReplacement r = cg::replacementBetween(from, to);
                ClassEditFile file;
                file.path = wide(path);
                file.edits.push_back(ByteEdit{ r.offset, r.length, r.text });
                edit.files.push_back(std::move(file));
            };
            set(before.headerPath, before.header, after.header);
            if (!before.sourcePath.empty()) {
                set(before.sourcePath, before.source, after.source);
            }
        }

        // A file's text after the edit's replacement for it (the text before when the edit doesn't touch it).
        std::string textAfter(const ClassEdit& edit, const std::string& path, const std::string& before)
        {
            for (const ClassEditFile& f : edit.files) {
                if (!sameFile(newui::wideToUtf8(f.path), path)) {
                    continue;
                }
                std::string out = before;
                std::vector<ByteEdit> sorted = f.edits;
                std::sort(sorted.begin(), sorted.end(), [](const ByteEdit& a, const ByteEdit& b) { return a.offset > b.offset; });
                for (const ByteEdit& e : sorted) {
                    out.replace(e.offset, e.length, e.text);
                }
                return out;
            }
            return before;
        }

        // A class renamed before its files were first saved: files named after it follow the new name (the .cpp's
        // include of the header and its CMake line with them). Once saved, the files keep their names.
        bool followFileNames(const std::string& oldName, const std::string& newName, const cg::MemberEditFiles& files,
                             const EditContext& context, ClassEdit& edit, std::string& error)
        {
            std::error_code ec;
            if (files.headerPath.empty() || fs::exists(fs::u8path(files.headerPath), ec)) {
                return true;
            }
            const fs::path header = fs::u8path(files.headerPath);
            const std::string oldStem = header.stem().u8string();
            std::string newStem;
            if (oldStem == oldName) {
                newStem = newName;
            } else if (oldStem == cg::snakeCase(oldName)) {
                newStem = cg::snakeCase(newName);
            } else if (oldStem == newui::toLowerCase(oldName)) {
                newStem = newui::toLowerCase(newName);
            } else {
                return true;   // named otherwise: left as it is
            }
            if (newStem == oldStem) {
                return true;
            }
            // Each unsaved file named so: taken away, and made again under the new name with its text after the edit.
            const auto move = [&](const std::string& path, const std::string& before, std::string& movedTo) {
                const fs::path p = fs::u8path(path);
                if (path.empty() || p.stem().u8string() != oldStem || fs::exists(p, ec)) {
                    return true;
                }
                movedTo = (p.parent_path() / fs::u8path(newStem + p.extension().u8string())).generic_u8string();
                if (fs::exists(fs::u8path(movedTo), ec) || !context.textOf(wide(movedTo)).empty()) {
                    error = fs::u8path(movedTo).filename().u8string() + " already exists";
                    return false;
                }
                std::string text = textAfter(edit, path, before);
                if (path == files.sourcePath) {
                    // Its include of the header, as written ("line_segment.h" or "geo/line_segment.h").
                    const std::string oldFile = oldStem + header.extension().u8string();
                    const std::string newFile = newStem + header.extension().u8string();
                    for (const char* lead : { "\"", "/" }) {
                        const std::size_t at = text.find(std::string(lead) + oldFile + "\"");
                        if (at != std::string::npos) {
                            text.replace(at + 1, oldFile.size(), newFile);
                            break;
                        }
                    }
                }
                for (auto it = edit.files.begin(); it != edit.files.end(); ++it) {
                    if (sameFile(newui::wideToUtf8(it->path), path)) {
                        edit.files.erase(it);
                        break;
                    }
                }
                edit.files.push_back(ClassEditFile{ wide(path), {}, ClassEditFile::Kind::Remove });
                edit.files.push_back(ClassEditFile{ wide(movedTo), { ByteEdit{ 0, 0, text } }, ClassEditFile::Kind::Create });
                return true;
            };
            std::string headerTo;
            std::string sourceTo;
            if (!move(files.headerPath, files.header, headerTo) || !move(files.sourcePath, files.source, sourceTo)) {
                return false;
            }
            return sourceTo.empty() || renameInBuild(context, files.sourcePath, sourceTo, edit, error);
        }
    }

    // A return type changed on a virtual: every override (and the slot above) changes with it, each in its own class's
    // files. Refused where one returns something else now (a covariant type wouldn't follow).
    static bool planOverridesReturn(const EditContext& context, const classmodel::Type& type, const MemberEditRequest& request,
                                    const cg::MemberEditFiles& files, const cg::MemberTarget& member, ClassEdit& edit, std::string& error)
    {
        const classmodel::Method* method = methodOf(type, request.memberId);
        if (method == nullptr || context.classes == nullptr) {
            return true;
        }
        const auto collapse = [](const std::string& s) {
            std::string out;
            for (char c : s) {
                if (c != ' ' && c != '\t') {
                    out += c;
                }
            }
            return out;
        };
        const std::string was = collapse(cg::returnTypeOf(files.header, member));
        const std::string wanted = trimmed(request.text);
        for (const auto& m : virtualFamily(*context.classes, type, *method)) {
            if (m.second == method) {
                continue;
            }
            cg::MemberEditFiles f;
            f.headerPath = headerOf(*m.first);
            f.sourcePath = CppClassEditBackend::sourceFileOf(*m.first, context);
            const std::string headerBefore = context.textOf(wide(f.headerPath));
            const std::string sourceBefore = f.sourcePath.empty() ? std::string() : context.textOf(wide(f.sourcePath));
            f.header = textAfter(edit, f.headerPath, headerBefore);
            f.source = f.sourcePath.empty() ? std::string() : textAfter(edit, f.sourcePath, sourceBefore);
            cg::MemberTarget target;
            if (!memberTarget(*m.first, m.second->id, f.sourcePath, target)) {
                error = m.first->name + "::" + m.second->name + " wasn't found";
                return false;
            }
            const std::string theirs = cg::returnTypeOf(f.header, target);
            if (collapse(theirs) != was) {
                error = m.first->name + "::" + m.second->name + " returns " + theirs + " (covariant): it wouldn't follow '" + wanted + "'";
                return false;
            }
            const cg::MemberEditResult r = cg::planReturnType(f, target, wanted);
            if (!r.ok) {
                error = m.first->name + "::" + m.second->name + ": " + r.error;
                return false;
            }
            cg::MemberEditFiles before = f;
            before.header = headerBefore;
            before.source = sourceBefore;
            cg::MemberEditResult after = r;
            if (!r.sourceChanged) {
                after.source = f.source;
            }
            replaceTexts(edit, before, after);
        }
        return true;
    }

    std::string CppClassEditBackend::spelledName(const classmodel::Type& holder, const classmodel::Type& target)
    {
        return spelledFrom(holder, target);
    }

    bool CppClassEditBackend::componentClass(const ClassSnapshot& classes, const classmodel::Type& type)
    {
        return isComponent(classes, type);
    }

    bool CppClassEditBackend::derives(const ClassSnapshot& classes, const classmodel::Type& derived, const classmodel::Type& base)
    {
        return derivesFrom(classes, derived, base);
    }

    std::string CppClassEditBackend::newClassId(const std::string& scope, const std::string& name, const std::string& templateParameter)
    {
        std::string id = "c:";
        std::size_t from = 0;
        while (!scope.empty()) {
            const std::size_t colon = scope.find("::", from);
            id += "@N@" + scope.substr(from, colon == std::string::npos ? std::string::npos : colon - from);
            if (colon == std::string::npos) {
                break;
            }
            from = colon + 2;
        }
        if (templateParameter.empty()) {
            return id + "@S@" + name;
        }
        return id + "@ST>1#" + (templateParameter.rfind("typename", 0) == 0 || templateParameter.rfind("class", 0) == 0 ? "T" : "NI") +
               "@" + name;
    }

    bool CppClassEditBackend::planNewClass(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit,
                                           std::string& error) const
    {
        const std::string name = trimmed(request.text);
        const std::string scope = trimmed(request.scope);
        if (!cg::isCppIdentifier(name)) {
            error = "'" + name + "' isn't a C++ name.";
            return false;
        }
        if (!validScope(scope)) {
            error = "'" + scope + "' isn't a namespace name.";
            return false;
        }
        const std::string qualified = scope.empty() ? name : scope + "::" + name;
        const classmodel::Type* neighbour = nullptr;
        if (context.classes != nullptr) {
            for (const auto& entry : context.classes->types) {
                if (entry.second->qualifiedName == qualified) {
                    error = (scope.empty() ? std::string("The project") : scope) + " already has a class named " + name + ".";
                    return false;
                }
            }
            neighbour = context.classes->find(request.nearClassId);
            const std::string folder = trimmed(request.folder);
            for (const auto& entry : context.classes->types) {
                // In the folder asked for, else in the same namespace.
                if (neighbour == nullptr && !folder.empty() && !headerOf(*entry.second).empty() &&
                    sameFile(fs::u8path(headerOf(*entry.second)).parent_path().generic_u8string(), folder)) {
                    neighbour = entry.second.get();
                }
            }
            for (const auto& entry : context.classes->types) {
                if (neighbour == nullptr && folder.empty() && scopeOf(entry.second->qualifiedName) == scope && !headerOf(*entry.second).empty()) {
                    neighbour = entry.second.get();
                }
            }
        }
        // Beside the neighbour, named as its files are; else in the project's include/ and src/ (or its root).
        std::string headerDir;
        std::string sourceDir;
        std::string neighbourHeader;
        std::string neighbourSource;
        std::string stem;
        std::string headerExt = ".h";
        if (neighbour != nullptr) {
            neighbourHeader = headerOf(*neighbour);
            neighbourSource = sourceFileOf(*neighbour, context);
            headerDir = fs::u8path(neighbourHeader).parent_path().generic_u8string();
            sourceDir = neighbourSource.empty() ? headerDir : fs::u8path(neighbourSource).parent_path().generic_u8string();
            const std::string ext = fs::u8path(neighbourHeader).extension().u8string();
            headerExt = ext == ".hpp" || ext == ".hh" || ext == ".hxx" ? ext : ".h";
            stem = cg::fileStemFor(name, fs::u8path(neighbourHeader).stem().u8string(), neighbour->name);
        } else {
            const fs::path root = fs::u8path(context.projectRoot);
            if (root.empty()) {
                error = "there is no folder open to put " + name + " in";
                return false;
            }
            std::string nsPath;
            for (char c : scope) {
                nsPath += c == ':' ? '/' : c;
            }
            for (std::size_t at = nsPath.find("//"); at != std::string::npos; at = nsPath.find("//")) {
                nsPath.erase(at, 1);
            }
            std::error_code ec;
            const bool split = fs::is_directory(root / "include", ec) && fs::is_directory(root / "src", ec);
            headerDir = (split ? root / "include" / fs::u8path(nsPath) : root / fs::u8path(nsPath)).lexically_normal().generic_u8string();
            sourceDir = (split ? root / "src" / fs::u8path(nsPath) : root / fs::u8path(nsPath)).lexically_normal().generic_u8string();
            stem = cg::snakeCase(name);
        }
        if (!trimmed(request.folder).empty()) {
            headerDir = fs::u8path(trimmed(request.folder)).generic_u8string();
            if (neighbour == nullptr || !sameFile(fs::u8path(neighbourHeader).parent_path().generic_u8string(), headerDir)) {
                sourceDir = headerDir;
                stem = cg::snakeCase(name);
            }
        }
        const bool isTemplate = !trimmed(request.text2).empty();
        cg::NewClassRequest r;
        r.name = name;
        r.scope = scope;
        if (isTemplate) {
            r.templateParams.push_back(trimmed(request.text2));
        }
        r.headerPath = (fs::u8path(headerDir) / fs::u8path(stem + headerExt)).generic_u8string();
        r.sourcePath = (fs::u8path(sourceDir) / fs::u8path(stem + ".cpp")).generic_u8string();
        for (const std::string& path : { r.headerPath, r.sourcePath }) {
            std::error_code ec;
            if (fs::exists(fs::u8path(path), ec) || !context.textOf(wide(path)).empty()) {
                if (path == r.sourcePath && isTemplate) {
                    continue;
                }
                error = fs::u8path(path).filename().u8string() + " already exists.";
                return false;
            }
        }
        r.include = includeFor(context, r.headerPath, r.sourcePath, neighbourHeader, neighbourSource);
        const std::string sample = neighbourHeader.empty() ? std::string() : context.textOf(wide(neighbourHeader));
        r.newline = sample.empty() ? "\n" : cg::newlineOf(sample);
        const cg::NewClassFiles made = cg::newClassFiles(r);
        edit.label = "Add class " + qualified;
        edit.subjects = { newClassId(scope, name, request.text2) };
        edit.files.push_back(ClassEditFile{ wide(r.headerPath), { ByteEdit{ 0, 0, made.header } }, ClassEditFile::Kind::Create });
        if (!isTemplate) {
            edit.files.push_back(ClassEditFile{ wide(r.sourcePath), { ByteEdit{ 0, 0, made.source } }, ClassEditFile::Kind::Create });
            const std::string besideSource = neighbourSource.empty() ? r.sourcePath : neighbourSource;
            std::string target = context.cmake != nullptr ? targetNear(*context.cmake, besideSource) : std::string();
            if (context.cmake != nullptr && target.empty()) {
                target = targetNear(*context.cmake, r.sourcePath);
            }
            if (!addToBuild(context, target, r.sourcePath, edit, error)) {
                return false;
            }
        }
        return true;
    }

    bool CppClassEditBackend::plan(const MemberEditRequest& request, const EditContext& context, ClassEdit& edit,
                                   std::string& error) const
    {
        if (request.op == MemberEditRequest::Op::NewClass) {
            return planNewClass(request, context, edit, error);
        }
        if (request.access == Access::Readable) {
            error = "C++ has no readable members";
            return false;
        }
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
        // The cross-check needs the index to have read the header as it is now: ask for that rather than skip it.
        std::shared_ptr<const classmodel::CodeIndex> index = context.index;
        if (index != nullptr && !index->readText(files.headerPath, files.header) && context.reindex) {
            if (std::shared_ptr<const classmodel::CodeIndex> fresh = context.reindex(files.headerPath, files.header)) {
                index = fresh;
            }
        }
        const std::string unsafe = crossCheck(*type, files.headerPath, files.header, index.get());
        if (!unsafe.empty()) {
            error = unsafe;
            return false;
        }
        const cg::ClassTarget owner = classTarget(*type);
        const cg::DefinitionPlace place = placeIn(*type, files.sourcePath);
        cg::MemberTarget member;
        const bool needsMember = request.op != MemberEditRequest::Op::AddField && request.op != MemberEditRequest::Op::AddMethod &&
                                 request.op != MemberEditRequest::Op::Override &&
                                 !(request.op == MemberEditRequest::Op::Implement && request.memberId.empty()) &&
                                 !(request.op == MemberEditRequest::Op::Rename && request.memberId.empty()) &&
                                 request.op != MemberEditRequest::Op::TemplateParameter &&
                                 request.op != MemberEditRequest::Op::RenameTemplateParameter &&
                                 request.op != MemberEditRequest::Op::NotTemplate && request.op != MemberEditRequest::Op::MoveNamespace &&
                                 request.op != MemberEditRequest::Op::AddRelationship && request.op != MemberEditRequest::Op::AddBase;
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
        if (request.op == MemberEditRequest::Op::Rename || request.op == MemberEditRequest::Op::FieldType ||
            request.op == MemberEditRequest::Op::Signature || request.op == MemberEditRequest::Op::MoveNamespace ||
            request.op == MemberEditRequest::Op::AddRelationship || request.op == MemberEditRequest::Op::AddBase ||
            request.op == MemberEditRequest::Op::TransferMember) {
            if (!planProjectEdit(request, context, index, *type, files, member, flags_, edit, error)) {
                return false;
            }
            if (request.op == MemberEditRequest::Op::Rename && request.memberId.empty() &&
                !followFileNames(type->name, trimmed(request.text), files, context, edit, error)) {
                return false;
            }
            if ((request.op == MemberEditRequest::Op::FieldType || request.op == MemberEditRequest::Op::Signature) &&
                !trimmed(request.addTemplateParameter).empty()) {
                // "New template parameter X": the class gets X (a template if it wasn't) in the same edit.
                cg::MemberEditFiles now = files;
                now.header = textAfter(edit, files.headerPath, files.header);
                now.source = files.sourcePath.empty() ? std::string() : textAfter(edit, files.sourcePath, files.source);
                const cg::MemberEditResult added = cg::planAddTemplateParameter(now, owner, request.addTemplateParameter);
                if (!added.ok) {
                    error = added.error;
                    return false;
                }
                replaceTexts(edit, files, added);
                if (added.sourceEmptied && !files.sourcePath.empty()) {
                    for (auto it = edit.files.begin(); it != edit.files.end(); ++it) {
                        if (sameFile(newui::wideToUtf8(it->path), files.sourcePath)) {
                            edit.files.erase(it);
                            break;
                        }
                    }
                    edit.files.push_back(ClassEditFile{ wide(files.sourcePath), {}, ClassEditFile::Kind::Remove });
                    if (!removeFromBuild(context, files.sourcePath, edit, error)) {
                        return false;
                    }
                }
                edit.label += " (" + type->name + " gets " + trimmed(request.addTemplateParameter) + ")";
            }
            return true;
        }
        cg::MemberEditResult result;
        std::string label;
        bool sourceIsNew = false;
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
                    // As the class's base list writes it: a template base needs its arguments (Holder<T>::reset).
                    b.baseQualifier = cg::baseAsWritten(files.header, owner, entry.second->qualifiedName);
                    if (b.baseQualifier.empty()) {
                        b.baseQualifier = entry.second->qualifiedName;
                    }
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
        case MemberEditRequest::Op::TemplateParameter:
            result = cg::planAddTemplateParameter(files, owner, request.text);
            label = type->templateParams.empty() ? "Make " + type->name + " a template" : "Add " + trimmed(request.text) + " to " + type->name;
            break;
        case MemberEditRequest::Op::RenameTemplateParameter:
            result = cg::planRenameTemplateParameter(files, owner, request.text2, request.text);
            label = "Rename " + request.text2 + " to " + trimmed(request.text) + " in " + type->name;
            break;
        case MemberEditRequest::Op::NotTemplate: {
            // Its definitions go to a .cpp beside the header, put in the build with the header's neighbours.
            if (files.sourcePath.empty()) {
                files.sourcePath = fs::u8path(files.headerPath).replace_extension(".cpp").generic_u8string();
                std::error_code ec;
                sourceIsNew = !fs::exists(fs::u8path(files.sourcePath), ec);
                files.source = sourceIsNew ? std::string() : context.textOf(wide(files.sourcePath));
            }
            result = cg::planRemoveTemplate(files, owner, fs::u8path(files.headerPath).filename().u8string(), scopeOf(type->qualifiedName));
            label = "Make " + type->name + " not a template";
            break;
        }
        case MemberEditRequest::Op::MemberTemplate:
            result = cg::planMemberTemplate(files, member, request.on, request.on ? request.text : std::string(), place);
            label = request.on ? "Make " + member.name + " a member template" : "Make " + member.name + " not a member template";
            break;
        case MemberEditRequest::Op::ReturnType: {
            result = cg::planReturnType(files, member, request.text);
            if (result.ok && !trimmed(request.addTemplateParameter).empty()) {
                cg::MemberEditFiles now = files;
                now.header = result.header;
                now.source = result.source;
                cg::MemberEditResult added = cg::planAddTemplateParameter(now, owner, request.addTemplateParameter);
                added.headerChanged = added.header != files.header;
                added.sourceChanged = added.source != files.source;
                result = added;
            }
            label = "Make " + member.name + " return " + trimmed(request.text);
            break;
        }
        case MemberEditRequest::Op::RenameParameter: {
            const std::vector<std::string> names = cg::parameterNamesOf(files.header, member);
            const std::string was = request.index < names.size() ? names[request.index] : std::string();
            result = cg::planRenameParameter(files, member, request.index, request.text);
            label = was.empty() ? "Name " + member.name + "'s parameter " + trimmed(request.text)
                                : "Rename " + was + " to " + trimmed(request.text) + " in " + member.name;
            break;
        }
        default:
            break;
        }
        if (!result.ok) {
            error = result.error;
            return false;
        }
        edit.label = label;
        edit.subjects = { request.memberId.empty() ? type->id : request.memberId };
        if (!addResult(context, files, result, sourceIsNew, edit, error)) {
            return false;
        }
        if (request.op == MemberEditRequest::Op::ReturnType && !planOverridesReturn(context, *type, request, files, member, edit, error)) {
            return false;
        }
        if (sourceIsNew && result.sourceChanged && context.cmake != nullptr &&
            !addToBuild(context, targetNear(*context.cmake, files.headerPath), files.sourcePath, edit, error)) {
            return false;
        }
        if (edit.files.empty()) {
            error = "nothing to change";
            return false;
        }
        Subject subject;
        if (makeSubject(request, context, flags_, subject)) {
            edit.ownChecks = checksOf(request, subject);
            for (const std::string& file : subject.compileFiles) {
                edit.reads.push_back(wide(file));
            }
            for (const Use& u : subject.uses) {
                edit.reads.push_back(wide(u.file));
            }
        }
        return true;
    }
}
