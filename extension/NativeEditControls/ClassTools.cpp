#include "ClassTools.h"

#include "ClassEditBackend.h"
#include "MemberEditMenu.h"

#include <classmodel/diagram.h>
#include <cpptools_codegen/projectedits.h>
#include <newui/utils.h>

#include <filesystem>
#include <set>
#include <stdexcept>

namespace cg = cpptools_codegen;

namespace CodeToolsVsix
{
    namespace
    {
        std::string str(const json5::value& v, const char* key)
        {
            const json5::value x = mcp::jget(v, key);
            return x.is_string() ? x.get_c_str() : "";
        }

        bool flag(const json5::value& v, const char* key, bool fallback)
        {
            const json5::value x = mcp::jget(v, key);
            return x.is_boolean() ? x.get_bool() : fallback;
        }

        const char* kindWord(classmodel::TypeKind kind)
        {
            switch (kind) {
            case classmodel::TypeKind::Struct: return "struct";
            case classmodel::TypeKind::Union: return "union";
            case classmodel::TypeKind::Enum: return "enum";
            case classmodel::TypeKind::Interface: return "interface";
            case classmodel::TypeKind::Record: return "record";
            case classmodel::TypeKind::Alias: return "alias";
            default: return "class";
            }
        }

        const char* relationWord(classmodel::RelationKind kind)
        {
            switch (kind) {
            case classmodel::RelationKind::Inherits: return "inherits";
            case classmodel::RelationKind::Implements: return "implements";
            case classmodel::RelationKind::Composes: return "owns";
            case classmodel::RelationKind::Shares: return "shares";
            case classmodel::RelationKind::Weak: return "weak";
            default: return "refers";
            }
        }

        const char* multiplicityWord(classmodel::Multiplicity m)
        {
            switch (m) {
            case classmodel::Multiplicity::Optional: return "optional";
            case classmodel::Multiplicity::Many: return "many";
            case classmodel::Multiplicity::Keyed: return "keyed";
            default: return "one";
            }
        }

        const char* certaintyWord(classmodel::Certainty c)
        {
            switch (c) {
            case classmodel::Certainty::Inferred: return "inferred";
            case classmodel::Certainty::Unknown: return "unknown";
            default: return "declared";
            }
        }

        const char* originWord(classmodel::Origin o)
        {
            switch (o) {
            case classmodel::Origin::Macro: return "macro";
            case classmodel::Origin::Conditional: return "conditional";
            case classmodel::Origin::Generated: return "generated";
            default: return "source";
            }
        }

        std::string where(const classmodel::SourceRange& r)
        {
            if (r.file.empty()) {
                return std::string();
            }
            return std::filesystem::u8path(r.file).generic_u8string() + ":" + std::to_string(r.line);
        }

        std::string lowered(const std::string& s)
        {
            return newui::toLowerCase(s);
        }

        std::string nameOf(const ClassSnapshot& classes, const std::string& id)
        {
            const classmodel::Type* t = classes.find(id);
            return t != nullptr ? t->qualifiedName : id;
        }

        void addTemplateParams(mcp::ResultBuilder& b, const std::vector<std::string>& params)
        {
            if (params.empty()) {
                return;
            }
            b.beginArray("templateParameters");
            for (const std::string& p : params) {
                b.str("", p);
            }
            b.end();
        }

        void addField(mcp::ResultBuilder& b, const classmodel::Field& f, const ClassSnapshot& classes, const std::string& from)
        {
            b.beginObject().str("name", f.name).str("type", f.type.spelling).str("access", classmodel::accessName(f.access));
            if (f.isStatic) {
                b.boolean("static", true);
            }
            if (f.initializer) {
                b.str("initializer", *f.initializer);
            }
            const classmodel::Classification& c = f.classification;
            if (c.role == classmodel::Classification::Role::Relation) {
                b.beginObject("relationship").str("kind", relationWord(c.kind)).str("multiplicity", multiplicityWord(c.multiplicity));
                b.str("certainty", certaintyWord(c.certainty));
                if (!c.targetId.empty()) {
                    b.str("target", nameOf(classes, c.targetId));
                }
                if (!c.container.empty()) {
                    b.str("container", c.container);
                }
                if (!c.badge.empty()) {
                    b.str("badge", c.badge);
                }
                b.end();
            }
            if (f.origin != classmodel::Origin::Source) {
                b.str("origin", originWord(f.origin));
            }
            b.str("at", where(f.decl));
            if (!from.empty()) {
                b.str("inheritedFrom", from);
            }
            b.end();
        }

        void addMethod(mcp::ResultBuilder& b, const classmodel::Method& m, const std::string& from)
        {
            b.beginObject().str("name", m.name).str("signature", m.signature).str("access", classmodel::accessName(m.access));
            std::vector<const char*> flags;
            const std::pair<bool, const char*> all[] = {
                { m.isVirtual, "virtual" }, { m.isPure, "pure" }, { m.isOverride, "override" }, { m.isConst, "const" }, { m.isStatic, "static" },
            };
            for (const auto& f : all) {
                if (f.first) {
                    flags.push_back(f.second);
                }
            }
            if (!flags.empty()) {
                b.beginArray("flags");
                for (const char* f : flags) {
                    b.str("", f);
                }
                b.end();
            }
            addTemplateParams(b, m.templateParams);
            if (m.origin != classmodel::Origin::Source) {
                b.str("origin", originWord(m.origin));
            }
            b.str("at", where(m.decl));
            b.str("definition", m.definition ? where(*m.definition) : std::string("no definition"));
            if (!from.empty()) {
                b.str("inheritedFrom", from);
            }
            b.end();
        }

        // A member of `type` by name; a method named twice needs its signature (`signature`, blanks ignored).
        bool memberNamed(const classmodel::Type& type, const std::string& name, const std::string& signature, std::string& id,
                         bool& isMethod, std::string& error)
        {
            const auto squeezed = [](std::string s) {
                std::string out;
                for (char c : s) {
                    if (c != ' ' && c != '\t') {
                        out += c;
                    }
                }
                return out;
            };
            for (const classmodel::Field& f : type.fields) {
                if (f.name == name) {
                    id = f.id;
                    isMethod = false;
                    return true;
                }
            }
            std::vector<const classmodel::Method*> found;
            for (const classmodel::Method& m : type.methods) {
                if (m.name == name && (signature.empty() || squeezed(m.signature) == squeezed(signature))) {
                    found.push_back(&m);
                }
            }
            if (found.size() == 1) {
                id = found.front()->id;
                isMethod = true;
                return true;
            }
            if (found.empty()) {
                error = type.qualifiedName + " has no member " + name + (signature.empty() ? "" : " with signature " + signature);
                return false;
            }
            error = type.qualifiedName + "::" + name + " is overloaded: give \"signature\" (one of:";
            for (const classmodel::Method* m : found) {
                error += " " + m->signature + ";";
            }
            error.back() = ')';
            return false;
        }

        bool accessOf(const std::string& word, classmodel::Access& out)
        {
            if (word.empty() || word == "public") {
                out = classmodel::Access::Public;
            } else if (word == "readable") {
                out = classmodel::Access::Readable;
            } else if (word == "protected") {
                out = classmodel::Access::Protected;
            } else if (word == "private") {
                out = classmodel::Access::Private;
            } else {
                return false;
            }
            return true;
        }

        std::string lastPart(const std::string& qualified)
        {
            const std::size_t colon = qualified.rfind("::");
            return colon == std::string::npos ? qualified : qualified.substr(colon + 2);
        }

        // "has-many-owned" -> "has many Shape, owned".
        std::string choiceWords(const std::string& choice, const std::string& target)
        {
            const std::pair<const char*, const char*> words[] = {
                { "has-one-owned", "has one %, owned" }, { "has-one-value", "has one %, by value" },
                { "has-many-owned", "has many %, owned" }, { "has-many-value", "has many %, by value" },
                { "keyed", "keyed %" }, { "refers-one", "refers to one %" }, { "refers-many", "refers to many %" },
                { "shares", "shares %" }, { "weak", "weak %" },
            };
            for (const auto& w : words) {
                if (choice == w.first) {
                    std::string out = w.second;
                    out.replace(out.find('%'), 1, target);
                    return out;
                }
            }
            return choice + " " + target;
        }

        // One operation as a request, and what it does in words. The model is the one the operation plans on.
        bool requestFor(const json5::value& op, const ClassSnapshot& classes, const ClassEdits& edits, MemberEditRequest& r,
                        std::string& words, std::string& error)
        {
            using Op = MemberEditRequest::Op;
            const std::string kind = str(op, "op");
            if (kind.empty()) {
                error = "each operation needs \"op\"";
                return false;
            }
            if (kind == "add_class") {
                r.op = Op::NewClass;
                r.text = str(op, "name");
                r.scope = str(op, "namespace");
                r.text2 = str(op, "template");
                r.folder = str(op, "folder");
                const std::string beside = str(op, "near");
                if (!beside.empty()) {
                    const classmodel::Type* besideType = classNamed(classes, beside, error);
                    if (besideType == nullptr) {
                        return false;
                    }
                    r.nearClassId = besideType->id;
                } else {
                    // Beside any class of the project: its folder and naming.
                    for (const auto& t : classes.types) {
                        if (!t.second->decl.file.empty() && t.second->language == "c++") {
                            r.nearClassId = t.first;
                            break;
                        }
                    }
                }
                if (r.text.empty()) {
                    error = "add_class needs \"name\"";
                    return false;
                }
                words = "Added class " + (r.scope.empty() ? r.text : r.scope + "::" + r.text) + (r.text2.empty() ? "" : " (template)");
                return true;
            }
            const classmodel::Type* type = classNamed(classes, str(op, "class"), error);
            if (type == nullptr) {
                return false;
            }
            r.classId = type->id;
            const std::string cls = type->name;
            const std::string memberName = str(op, "member");
            bool isMethod = false;
            const auto needMember = [&]() {
                if (memberName.empty()) {
                    error = kind + " needs \"member\"";
                    return false;
                }
                return memberNamed(*type, memberName, str(op, "signature"), r.memberId, isMethod, error);
            };
            const auto needClass = [&](const char* key, std::string& id) {
                const classmodel::Type* other = classNamed(classes, str(op, key), error);
                if (other == nullptr) {
                    return false;
                }
                id = other->id;
                return true;
            };
            const std::string qualified = cls + "::" + memberName;
            if (kind == "add_field" || kind == "add_method") {
                r.op = kind == "add_field" ? Op::AddField : Op::AddMethod;
                r.text = str(op, "declaration");
                if (r.text.empty()) {
                    error = kind + " needs \"declaration\"";
                    return false;
                }
                if (!accessOf(str(op, "access"), r.access)) {
                    error = "access is public, protected or private (a bob field: public, readable or private)";
                    return false;
                }
                if (kind == "add_field" && str(op, "access").empty()) {
                    r.access = classmodel::Access::Private;
                }
                words = std::string(kind == "add_field" ? "Added field " : "Added method ") + r.text + " to " + cls;
                return true;
            }
            if (kind == "delete") {
                r.op = Op::Delete;
                if (!needMember()) {
                    return false;
                }
                words = "Deleted " + qualified;
                return true;
            }
            if (kind == "set_access") {
                r.op = Op::Access;
                if (!needMember()) {
                    return false;
                }
                if (!accessOf(str(op, "access"), r.access) || str(op, "access").empty()) {
                    error = "set_access needs \"access\": public, protected or private (a bob field: public, readable or private)";
                    return false;
                }
                r.moveField = flag(op, "moveField", false);
                words = "Made " + qualified + " " + str(op, "access");
                return true;
            }
            if (kind == "move") {
                r.op = Op::Move;
                if (!needMember()) {
                    return false;
                }
                std::string anchor;
                bool anchorMethod = false;
                if (!memberNamed(*type, str(op, "anchor"), str(op, "anchorSignature"), anchor, anchorMethod, error)) {
                    return false;
                }
                r.anchorId = anchor;
                r.after = flag(op, "after", false);
                words = "Moved " + qualified + (r.after ? " after " : " before ") + str(op, "anchor");
                return true;
            }
            if (kind == "toggle") {
                r.op = Op::Toggle;
                if (!needMember()) {
                    return false;
                }
                const std::string which = str(op, "flag");
                const std::pair<const char*, MemberEditRequest::Toggle> toggles[] = {
                    { "virtual", MemberEditRequest::Toggle::Virtual }, { "const", MemberEditRequest::Toggle::Const },
                    { "static", MemberEditRequest::Toggle::Static }, { "override", MemberEditRequest::Toggle::Override },
                    { "pure", MemberEditRequest::Toggle::Pure },
                };
                bool known = false;
                for (const auto& t : toggles) {
                    if (which == t.first) {
                        r.toggle = t.second;
                        known = true;
                    }
                }
                if (!known) {
                    error = "toggle needs \"flag\": virtual, const, static, override or pure";
                    return false;
                }
                r.on = flag(op, "on", true);
                words = "Made " + qualified + (r.on ? " " : " not ") + which;
                return true;
            }
            if (kind == "initializer" || kind == "doc_comment") {
                r.op = kind == "initializer" ? Op::Initializer : Op::DocComment;
                if (!needMember()) {
                    return false;
                }
                r.text = str(op, "text");
                words = std::string(kind == "initializer" ? "Set the initializer of " : "Set the comment of ") + qualified;
                return true;
            }
            if (kind == "implement") {
                r.op = Op::Implement;
                if (!memberName.empty() && !needMember()) {
                    return false;
                }
                words = memberName.empty() ? "Implemented " + cls + "'s undefined methods" : "Implemented " + qualified;
                return true;
            }
            if (kind == "override") {
                r.op = Op::Override;
                const ClassEditBackend* backend = edits.backendFor(type->language);
                if (backend == nullptr) {
                    error = "classes in " + type->language + " can't be edited here yet";
                    return false;
                }
                const auto offered = backend->overridable(classes, type->id);
                for (const json5::value& m : json5::array_view(mcp::jget(op, "methods"))) {
                    const std::string wanted = m.is_string() ? m.get_c_str() : "";
                    bool found = false;
                    for (const auto& o : offered) {
                        const classmodel::Type* owner = nullptr;
                        std::string methodName;
                        for (const auto& t : classes.types) {
                            for (const classmodel::Method& bm : t.second->methods) {
                                if (bm.id == o.first) {
                                    owner = t.second.get();
                                    methodName = bm.name;
                                }
                            }
                        }
                        const bool match = wanted == methodName || wanted == o.second ||
                                           (owner != nullptr && (wanted == owner->name + "::" + methodName ||
                                                                 wanted == owner->qualifiedName + "::" + methodName));
                        if (match && !found) {
                            r.baseMethodIds.push_back(o.first);
                            found = true;
                        }
                    }
                    if (!found) {
                        error = "nothing named " + wanted + " can be overridden in " + cls;
                        return false;
                    }
                }
                if (r.baseMethodIds.empty()) {
                    error = "override needs \"methods\" (names of the bases' virtual methods)";
                    return false;
                }
                words = "Overrode " + std::to_string(r.baseMethodIds.size()) + (r.baseMethodIds.size() == 1 ? " method" : " methods") + " in " + cls;
                return true;
            }
            if (kind == "rename") {
                r.op = Op::Rename;
                if (!memberName.empty() && !needMember()) {
                    return false;
                }
                r.text = str(op, "name");
                if (r.text.empty()) {
                    error = "rename needs \"name\"";
                    return false;
                }
                words = "Renamed " + (memberName.empty() ? type->qualifiedName : qualified) + " to " + r.text;
                return true;
            }
            if (kind == "change_type" || kind == "change_return_type") {
                r.op = kind == "change_type" ? Op::FieldType : Op::ReturnType;
                if (!needMember()) {
                    return false;
                }
                r.text = str(op, "type");
                r.addTemplateParameter = str(op, "addTemplateParameter");
                r.removeDeletes = flag(op, "removeDeletes", false);
                if (r.text.empty()) {
                    error = kind + " needs \"type\"";
                    return false;
                }
                words = std::string(kind == "change_type" ? "Changed the type of " : "Changed the return type of ") + qualified + " to " + r.text;
                return true;
            }
            if (kind == "change_signature") {
                r.op = Op::Signature;
                if (!needMember()) {
                    return false;
                }
                for (const json5::value& p : json5::array_view(mcp::jget(op, "parameters"))) {
                    MemberEditParameter param;
                    const json5::value from = mcp::jget(p, "from");
                    param.from = from.is_number() ? static_cast<int>(from.get<double>()) : -1;
                    param.declaration = str(p, "declaration");
                    param.defaultValue = str(p, "default");
                    param.valueAtCalls = str(p, "valueAtCalls");
                    r.parameters.push_back(param);
                }
                r.callsMayFail = flag(op, "callsMayFail", false);
                words = "Changed the parameters of " + qualified;
                return true;
            }
            if (kind == "add_template_parameter" || kind == "make_template") {
                r.op = Op::TemplateParameter;
                r.text = str(op, "parameter");
                if (r.text.empty()) {
                    error = kind + " needs \"parameter\" (\"typename T\", \"int N\")";
                    return false;
                }
                words = "Added template parameter " + r.text + " to " + cls;
                return true;
            }
            if (kind == "rename_template_parameter") {
                r.op = Op::RenameTemplateParameter;
                r.text2 = str(op, "from");
                r.text = str(op, "to");
                words = "Renamed template parameter " + r.text2 + " of " + cls + " to " + r.text;
                return true;
            }
            if (kind == "remove_template_parameter" || kind == "not_template") {
                if (kind == "remove_template_parameter" && type->templateParams.size() > 1) {
                    error = "removing one of several template parameters isn't supported yet (not_template removes them all)";
                    return false;
                }
                r.op = Op::NotTemplate;
                words = cls + " is no longer a template";
                return true;
            }
            if (kind == "member_template") {
                r.op = Op::MemberTemplate;
                if (!needMember()) {
                    return false;
                }
                r.on = flag(op, "on", true);
                r.text = str(op, "parameters");
                words = r.on ? "Made " + qualified + " a member template" : qualified + " is no longer a member template";
                return true;
            }
            if (kind == "rename_parameter") {
                r.op = Op::RenameParameter;
                if (!needMember()) {
                    return false;
                }
                const json5::value index = mcp::jget(op, "index");
                r.index = index.is_number() ? static_cast<std::size_t>(index.get<double>()) : 0;
                r.text = str(op, "name");
                words = "Renamed parameter " + std::to_string(r.index) + " of " + qualified + " to " + r.text;
                return true;
            }
            if (kind == "move_namespace") {
                r.op = Op::MoveNamespace;
                r.text = str(op, "namespace");
                words = "Moved " + type->qualifiedName + " to " + (r.text.empty() ? std::string("the global namespace") : r.text);
                return true;
            }
            if (kind == "add_relationship") {
                r.op = Op::AddRelationship;
                r.access = classmodel::Access::Private;   // as the diagram writes it
                if (!needClass("to", r.nearClassId)) {
                    return false;
                }
                r.text = str(op, "choice");
                r.text2 = str(op, "name");
                r.scope = str(op, "key");
                const std::string target = lastPart(nameOf(classes, r.nearClassId));
                const bool many = r.text == "has-many-owned" || r.text == "has-many-value" || r.text == "refers-many" || r.text == "keyed";
                const std::string field = r.text2.empty() ? cg::relationFieldName(target, many) : r.text2;
                words = r.text == "inherits" ? "Made " + cls + " derive from " + target
                                             : "Added field " + field + " (" + choiceWords(r.text, target) + ") to " + cls;
                if (r.text == "inherits") {
                    r.op = Op::AddBase;
                    r.access = classmodel::Access::Public;
                }
                return true;
            }
            if (kind == "add_base") {
                r.op = Op::AddBase;
                if (!needClass("base", r.nearClassId)) {
                    return false;
                }
                if (!accessOf(str(op, "access"), r.access)) {
                    error = "access is public, protected or private";
                    return false;
                }
                words = "Made " + cls + " derive from " + lastPart(nameOf(classes, r.nearClassId));
                return true;
            }
            if (kind == "set_ownership") {
                r.op = Op::FieldType;
                if (!needMember()) {
                    return false;
                }
                cg::RelationShape now;
                bool raw = false;
                if (!fieldShape(classes, r.classId, r.memberId, now, raw)) {
                    error = qualified + " holds no class (set_ownership is for a field that holds one)";
                    return false;
                }
                cg::RelationShape to = now;
                const std::string ownership = str(op, "ownership");
                const std::string count = str(op, "count");
                const std::pair<const char*, cg::Ownership> owners[] = {
                    { "value", cg::Ownership::Value }, { "unique", cg::Ownership::Unique }, { "shared", cg::Ownership::Shared },
                    { "weak", cg::Ownership::Weak }, { "refers", cg::Ownership::Refers },
                };
                const std::pair<const char*, cg::Count> counts[] = {
                    { "one", cg::Count::One }, { "optional", cg::Count::Optional }, { "many", cg::Count::Many }, { "keyed", cg::Count::Keyed },
                };
                bool known = ownership.empty();
                for (const auto& o : owners) {
                    if (ownership == o.first) {
                        to = withOwnership(now, o.second);
                        known = true;
                    }
                }
                bool knownCount = count.empty();
                for (const auto& c : counts) {
                    if (count == c.first) {
                        to.count = c.second;
                        knownCount = true;
                    }
                }
                if (!known || !knownCount || (ownership.empty() && count.empty())) {
                    error = "set_ownership needs \"ownership\" (value, unique, shared, weak, refers) and/or \"count\" (one, optional, many, keyed)";
                    return false;
                }
                r.text = cg::relationType(to);
                r.removeDeletes = raw && to.ownership == cg::Ownership::Unique;
                words = "Changed " + qualified + " to " + r.text;
                return true;
            }
            if (kind == "transfer_member") {
                r.op = Op::TransferMember;
                if (!needMember()) {
                    return false;
                }
                if (!needClass("to", r.nearClassId)) {
                    return false;
                }
                r.text = str(op, "kind");
                r.text2 = str(op, "throughField");
                if (r.text != "pull" && r.text != "push" && r.text != "move" && r.text != "copy") {
                    error = "transfer_member needs \"kind\": pull, push, move or copy";
                    return false;
                }
                const std::string target = lastPart(nameOf(classes, r.nearClassId));
                const char* verb = r.text == "pull" ? "Pulled " : r.text == "push" ? "Pushed " : r.text == "move" ? "Moved " : "Copied ";
                words = verb + qualified + (r.text == "pull" ? " up to " : r.text == "push" ? " down to " : " to ") + target;
                return true;
            }
            error = "unknown operation \"" + kind + "\"";
            return false;
        }
    }

    const classmodel::Type* classNamed(const ClassSnapshot& classes, const std::string& name, std::string& error)
    {
        if (name.empty()) {
            error = "\"class\" is required";
            return nullptr;
        }
        std::string wanted = name;
        if (wanted.rfind("::", 0) == 0) {
            wanted = wanted.substr(2);
        }
        std::vector<const classmodel::Type*> plain;
        for (const auto& t : classes.types) {
            if (t.second->qualifiedName == wanted) {
                return t.second.get();
            }
            if (t.second->name == wanted) {
                plain.push_back(t.second.get());
            }
        }
        if (plain.size() == 1) {
            return plain.front();
        }
        if (plain.empty()) {
            error = "no class " + name + " in the class model (class_find lists them)";
        } else {
            error = name + " names several classes; qualify it:";
            for (const classmodel::Type* t : plain) {
                error += " " + t->qualifiedName;
            }
        }
        return nullptr;
    }

    void findClasses(mcp::ResultBuilder& b, const ClassSnapshot& classes, const std::string& filter, std::size_t limit)
    {
        const std::string wanted = lowered(filter);
        std::size_t matched = 0;
        b.beginArray("classes");
        for (const auto& t : classes.types) {
            const classmodel::Type& type = *t.second;
            if (type.kind == classmodel::TypeKind::Alias || (!wanted.empty() && lowered(type.qualifiedName).find(wanted) == std::string::npos)) {
                continue;
            }
            if (++matched > limit) {
                continue;
            }
            b.beginObject().str("name", type.qualifiedName).str("kind", kindWord(type.kind));
            b.str("at", where(type.definition ? *type.definition : type.decl));
            addTemplateParams(b, type.templateParams);
            b.end();
        }
        b.end();
        b.num("matched", static_cast<double>(matched));
        if (matched > limit) {
            b.str("note", "only the first " + std::to_string(limit) + " are listed: narrow the filter or raise limit");
        }
    }

    bool describeClass(mcp::ResultBuilder& b, const ClassSnapshot& classes, const std::string& name, bool inherited, std::string& error)
    {
        const classmodel::Type* type = classNamed(classes, name, error);
        if (type == nullptr) {
            return false;
        }
        b.str("name", type->qualifiedName).str("kind", kindWord(type->kind)).str("language", type->language);
        b.str("at", where(type->definition ? *type->definition : type->decl));
        addTemplateParams(b, type->templateParams);
        b.beginArray("bases");
        for (std::size_t i = 0; i < type->baseIds.size(); ++i) {
            b.str("", i < type->baseNames.size() ? type->baseNames[i] : nameOf(classes, type->baseIds[i]));
        }
        for (const std::string& s : type->baseSpellings) {
            b.str("", s + " (not found)");
        }
        b.end();
        b.beginArray("derived");
        for (const classmodel::Type* d : classes.derivedFrom(type->id)) {
            b.str("", d->qualifiedName);
        }
        b.end();
        b.beginArray("accessSections");
        for (classmodel::Access a : type->accessLevels) {
            b.str("", classmodel::accessName(a));
        }
        b.end();
        // Its own members, then (inherited) those of its project bases, nearest first.
        std::vector<std::pair<const classmodel::Type*, std::string>> owners{ { type, std::string() } };
        if (inherited) {
            std::set<std::string> seen{ type->id };
            for (std::size_t i = 0; i < owners.size(); ++i) {
                for (const std::string& base : owners[i].first->baseIds) {
                    const classmodel::Type* bt = classes.find(base);
                    if (bt != nullptr && seen.insert(base).second) {
                        owners.emplace_back(bt, bt->qualifiedName);
                    }
                }
            }
        }
        b.beginArray("fields");
        for (const auto& o : owners) {
            for (const classmodel::Field& f : o.first->fields) {
                if (o.second.empty() || f.access != classmodel::Access::Private) {
                    addField(b, f, classes, o.second);
                }
            }
        }
        b.end();
        b.beginArray("methods");
        for (const auto& o : owners) {
            for (const classmodel::Method& m : o.first->methods) {
                if (o.second.empty() || m.access != classmodel::Access::Private) {
                    addMethod(b, m, o.second);
                }
            }
        }
        b.end();
        if (classes.problems != nullptr) {
            const auto found = classes.problems->find(type->id);
            if (found != classes.problems->end()) {
                b.beginArray("problems");
                for (const std::string& p : found->second) {
                    b.str("", p);
                }
                b.end();
            }
        }
        return true;
    }

    bool describeRelations(mcp::ResultBuilder& b, const ClassSnapshot& classes, const std::string& name, std::size_t depth,
                           std::string& error)
    {
        const classmodel::Type* start = classNamed(classes, name, error);
        if (start == nullptr) {
            return false;
        }
        // Every relation once, from each type's own members.
        std::vector<classmodel::Relation> all;
        for (const auto& t : classes.types) {
            for (const classmodel::Relation& r : classmodel::relationsOf(*t.second)) {
                all.push_back(r);
            }
        }
        std::set<std::string> reached{ start->id };
        std::vector<std::string> frontier{ start->id };
        std::vector<const classmodel::Relation*> edges;
        std::set<const classmodel::Relation*> taken;
        for (std::size_t step = 0; step < depth && !frontier.empty(); ++step) {
            std::vector<std::string> next;
            for (const std::string& id : frontier) {
                for (const classmodel::Relation& r : all) {
                    if ((r.fromId != id && r.toId != id) || !taken.insert(&r).second) {
                        continue;
                    }
                    edges.push_back(&r);
                    for (const std::string& end : { r.fromId, r.toId }) {
                        if (reached.insert(end).second) {
                            next.push_back(end);
                        }
                    }
                }
            }
            frontier = std::move(next);
        }
        b.str("class", start->qualifiedName).num("depth", static_cast<double>(depth));
        b.beginArray("classes");
        for (const std::string& id : reached) {
            b.str("", nameOf(classes, id));
        }
        b.end();
        b.beginArray("edges");
        for (const classmodel::Relation* r : edges) {
            b.beginObject().str("from", nameOf(classes, r->fromId)).str("to", nameOf(classes, r->toId)).str("kind", relationWord(r->kind));
            if (r->kind != classmodel::RelationKind::Inherits && r->kind != classmodel::RelationKind::Implements) {
                b.str("multiplicity", multiplicityWord(r->multiplicity)).str("certainty", certaintyWord(r->certainty));
            }
            if (!r->viaMember.empty()) {
                b.str("via", r->viaMember);
            }
            if (!r->container.empty()) {
                b.str("container", r->container);
            }
            if (!r->badge.empty()) {
                b.str("badge", r->badge);
            }
            b.end();
        }
        b.end();
        return true;
    }

    ClassToolEdit runClassEdit(ClassEdits& edits, const json5::value& operations, const ClassesNow& classesNow, const std::string& who)
    {
        ClassToolEdit result;
        if (!operations.is_array() || json5::array_view(operations).size() == 0) {
            result.error = "\"operations\" must be a non-empty array";
            return result;
        }
        edits.beginGroup();
        std::vector<std::pair<std::wstring, std::wstring>> changed;   // the files the operation before changed
        std::vector<std::wstring> touched;
        std::size_t index = 0;
        const auto fail = [&](const std::string& what, const std::string& why) {
            edits.cancelGroup();
            std::vector<std::pair<std::wstring, std::wstring>> back;
            for (const std::wstring& path : touched) {
                back.emplace_back(path, newui::utf8ToWide(edits.textOf(path)));
            }
            if (!back.empty()) {
                classesNow(back);   // the model as the files are again
            }
            result = ClassToolEdit();
            result.error = "operation " + std::to_string(index) + (what.empty() ? "" : " (" + what + ")") + ": " + why +
                           (index > 1 ? "; the operations before it were taken back" : "") + "; nothing was changed";
            return result;
        };
        for (const json5::value& op : json5::array_view(operations)) {
            ++index;
            const std::string kind = str(op, "op");
            try {
                const std::shared_ptr<const ClassSnapshot> classes = classesNow(changed);
                if (classes == nullptr) {
                    return fail(kind, "the class model isn't ready yet (the folder is still loading)");
                }
                MemberEditRequest request;
                std::string words;
                std::string error;
                if (!requestFor(op, *classes, edits, request, words, error)) {
                    return fail(kind, error);
                }
                const std::uint64_t before = edits.lastEditId();
                if (!edits.request(request, error)) {
                    return fail(kind, error);
                }
                changed = edits.lastEditId() != before ? edits.changesOf(edits.lastEditId()) : decltype(changed)();
                for (const auto& c : changed) {
                    bool known = false;
                    for (const std::wstring& t : touched) {
                        known = known || newui::toLowerCase(newui::wideToUtf8(t)) == newui::toLowerCase(newui::wideToUtf8(c.first));
                    }
                    if (!known) {
                        touched.push_back(c.first);
                    }
                }
                if (changed.size() > 1) {
                    words += " (" + std::to_string(changed.size()) + " files)";
                }
                result.done.push_back(words);
            } catch (const std::exception& e) {
                return fail(kind, e.what());
            }
        }
        std::string label;
        for (const std::string& w : result.done) {
            label += (label.empty() ? "" : "; ") + w;
        }
        result.undo = who + ": " + label;
        result.id = edits.endGroup(result.undo);
        // The last operation's files are read again too, for whoever reads the model next.
        if (!changed.empty()) {
            classesNow(changed);
        }
        for (const auto& c : edits.changesOf(result.id)) {
            result.files.push_back(c.first);
        }
        result.ok = true;
        return result;
    }
}
