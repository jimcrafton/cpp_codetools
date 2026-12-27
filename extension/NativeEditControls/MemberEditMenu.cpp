#include "MemberEditMenu.h"

#include "ChangeSignatureDialog.h"
#include "ExplorerClasses.h"

#include <cpptools_codegen/projectedits.h>

#include <newui/menus.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <algorithm>
#include <cctype>
#include <utility>
#include <vector>

namespace CodeToolsVsix
{
    namespace
    {
        const char* accessWord(classmodel::Access access)
        {
            switch (access) {
                case classmodel::Access::Public: return "public";
                case classmodel::Access::Readable: return "readable";
                case classmodel::Access::Protected: return "protected";
                case classmodel::Access::Private: return "private";
                default: return "";
            }
        }

        bool askText(newui::View* owner, const std::string& title, const std::string& message, std::string& text, bool multiLine)
        {
            newui::TextInputDialog dialog;
            dialog.setTitle(title);
            dialog.setMessage(message);
            dialog.setMultiLine(multiLine);
            dialog.setText(newui::utf8ToUtf16(text));
            const bool ok = dialog.showModal(owner) == newui::DialogResult::Ok;
            text = newui::utf16ToUtf8(dialog.text());
            return ok;
        }
    }

    bool memberAccess(const classmodel::Type& type, const std::string& memberId, classmodel::Access& access, bool& isField)
    {
        for (const classmodel::Field& f : type.fields) {
            if (f.id == memberId) {
                access = f.access;
                isField = true;
                return true;
            }
        }
        for (const classmodel::Method& m : type.methods) {
            if (m.id == memberId) {
                access = m.access;
                isField = false;
                return true;
            }
        }
        return false;
    }

    bool fieldShape(const ClassSnapshot& classes, const std::string& classId, const std::string& memberId,
                    cpptools_codegen::RelationShape& now, bool& raw)
    {
        namespace cg = cpptools_codegen;
        const classmodel::Type* type = classes.find(classId);
        const classmodel::Field* field = nullptr;
        if (type != nullptr) {
            for (const classmodel::Field& f : type->fields) {
                field = f.id == memberId ? &f : field;
            }
        }
        if (field == nullptr || field->isStatic || !cg::relationShapeOf(field->type.spelling, now)) {
            return false;
        }
        const classmodel::Classification& c = field->classification;
        const bool holdsClass = (c.role == classmodel::Classification::Role::Relation && c.kind != classmodel::RelationKind::Inherits) ||
                                classes.findByName(now.target) != nullptr;
        if (!holdsClass) {
            // The target as written may be unqualified: any class of that name.
            bool named = false;
            for (const auto& t : classes.types) {
                named = named || t.second->name == now.target;
            }
            if (!named) {
                return false;
            }
        }
        raw = c.badge == "owns (raw)?";
        // A newui component it owns is a plain pointer: owned stays `T*`.
        if (c.kind == classmodel::RelationKind::Composes && now.ownership == cg::Ownership::Refers && !raw) {
            now.ownership = cg::Ownership::Unique;
            now.component = true;
        }
        return true;
    }

    cpptools_codegen::RelationShape withOwnership(const cpptools_codegen::RelationShape& now, cpptools_codegen::Ownership ownership)
    {
        namespace cg = cpptools_codegen;
        cg::RelationShape s = now;
        s.ownership = ownership;
        if (ownership == cg::Ownership::Refers) {
            s.component = false;
        }
        if (ownership == cg::Ownership::Value && s.count == cg::Count::Optional && now.ownership != cg::Ownership::Value) {
            s.count = cg::Count::One;
        }
        return s;
    }

    bool addOwnershipItems(newui::MenuItem& menu, const ClassSnapshot& classes, const MemberMenuPlace& place,
                           const std::function<void(const MemberEditAction&)>& chosen)
    {
        namespace cg = cpptools_codegen;
        cg::RelationShape now;
        bool raw = false;
        if (!fieldShape(classes, place.classId, place.memberId, now, raw)) {
            return false;
        }
        const std::string current = cg::relationType(now);
        auto item = [&menu, &chosen, &place](const std::string& label, const std::string& typeText, bool checked, bool enabled, bool removeDeletes) {
            newui::MenuItem* entry = menu.addChild(new newui::MenuItem(label + "\t" + typeText));
            entry->setChecked(checked);
            entry->state().setEnabled(enabled);
            MemberEditAction action;
            action.request.op = MemberEditRequest::Op::FieldType;
            action.request.classId = place.classId;
            action.request.memberId = place.memberId;
            action.request.text = typeText;
            action.request.removeDeletes = removeDeletes;
            entry->onClick.add([chosen, action](newui::MenuItem&) {
                chosen(action);
                return newui::SyncReturn::Handled;
            });
        };
        const std::pair<const char*, cg::Ownership> owners[] = {
            { "Owns by &value", cg::Ownership::Value }, { "&Owns (unique_ptr)", cg::Ownership::Unique }, { "&Shares", cg::Ownership::Shared },
            { "&Weak", cg::Ownership::Weak }, { "&Refers", cg::Ownership::Refers },
        };
        for (const auto& o : owners) {
            const std::string t = cg::relationType(withOwnership(now, o.second));
            const bool checked = now.ownership == o.second && !raw;
            item(o.first, t, checked, t != current, false);
        }
        if (raw) {
            cg::RelationShape s = now;
            s.ownership = cg::Ownership::Unique;
            item("Make it unique_ptr and remove the &deletes", cg::relationType(s), false, true, true);
        }
        menu.addChild(new newui::MenuItem("-"))->setSeparator(true);
        const std::pair<const char*, cg::Count> counts[] = {
            { "O&ne", cg::Count::One }, { "Op&tional", cg::Count::Optional }, { "&Many", cg::Count::Many }, { "&Keyed", cg::Count::Keyed },
        };
        for (const auto& k : counts) {
            cg::RelationShape s = now;
            s.count = k.second;
            const std::string t = cg::relationType(s);
            item(k.first, t, now.count == k.second, t != current, false);
        }
        return true;
    }

    void addMemberEditItems(newui::MenuItem& menu, const ClassSnapshot& classes, const ClassEditBackend* backend,
                            const MemberMenuPlace& place, const std::function<void(const MemberEditAction&)>& chosen)
    {
        const classmodel::Type* type = classes.find(place.classId);
        if (type == nullptr) {
            return;
        }
        auto disabled = [&menu](const std::string& label) {
            menu.addChild(new newui::MenuItem(label))->state().setEnabled(false);
        };
        auto add = [&menu, chosen](newui::MenuItem& into, const std::string& label, MemberEditAction action, bool checked = false) {
            newui::MenuItem* entry = into.addChild(new newui::MenuItem(label));
            entry->setChecked(checked);
            entry->onClick.add([chosen, action](newui::MenuItem&) {
                chosen(action);
                return newui::SyncReturn::Handled;
            });
        };
        auto request = [&place](MemberEditRequest::Op op) {
            MemberEditAction a;
            a.request.op = op;
            a.request.classId = place.classId;
            a.request.memberId = place.memberId;
            return a;
        };
        if (backend == nullptr) {
            disabled("Classes in " + type->language + " can't be edited here yet");
            return;
        }
        if (!place.memberId.empty()) {
            classmodel::Access current = classmodel::Access::None;
            bool isField = false;
            if (!memberAccess(*type, place.memberId, current, isField)) {
                return;   // inherited: edit it in its own class
            }
            const std::string why = backend->notEditable(*type, place.memberId);
            if (!why.empty()) {
                disabled("Not editable here: " + why);
                return;
            }
            const classmodel::Method* self = nullptr;
            for (const classmodel::Method& m : type->methods) {
                self = m.id == place.memberId ? &m : self;
            }
            const bool special = self != nullptr && (self->name == type->name || self->name == "~" + type->name);
            if (!special && backend->supports(MemberEditRequest::Op::Rename)) {
                MemberEditAction renameIt = request(MemberEditRequest::Op::Rename);
                renameIt.ask = MemberEditAction::Ask::Rename;
                add(menu, "Re&name (F2)", renameIt);
            }
            if (self == nullptr && backend->supports(MemberEditRequest::Op::FieldType)) {
                MemberEditAction typeIt = request(MemberEditRequest::Op::FieldType);
                typeIt.ask = MemberEditAction::Ask::FieldType;
                add(menu, "Change T&ype", typeIt);
                newui::MenuItem* ownership = new newui::MenuItem("O&wnership");
                if (addOwnershipItems(*ownership, classes, place, chosen)) {
                    menu.addChild(ownership);
                } else {
                    ownership->free();
                }
            } else if (self != nullptr && !special && backend->supports(MemberEditRequest::Op::Signature)) {
                MemberEditAction signature = request(MemberEditRequest::Op::Signature);
                signature.ask = MemberEditAction::Ask::Signature;
                add(menu, "Change Si&gnature...", signature);
            }
            auto separate = [&menu]() {
                if (!menu.children().empty()) {
                    menu.addChild(new newui::MenuItem("-"))->setSeparator(true);
                }
            };
            separate();
            for (classmodel::Access level : type->accessLevels) {
                if (level == current || (level == classmodel::Access::Readable && !isField)) {
                    continue;
                }
                MemberEditAction a = request(MemberEditRequest::Op::Access);
                a.request.access = level;
                add(menu, level == classmodel::Access::Public      ? "Make &Public"
                          : level == classmodel::Access::Readable  ? "Make Rea&dable"
                          : level == classmodel::Access::Protected ? "Make P&rotected"
                                                                    : "Make Pri&vate",
                    a);
            }
            separate();
            const classmodel::Method* method = nullptr;
            for (const classmodel::Method& m : type->methods) {
                method = m.id == place.memberId ? &m : method;
            }
            if (method != nullptr && backend->supports(MemberEditRequest::Op::Toggle)) {
                const std::pair<const char*, std::pair<MemberEditRequest::Toggle, bool>> toggles[] = {
                    { "&Virtual", { MemberEditRequest::Toggle::Virtual, method->isVirtual } },
                    { "&Const", { MemberEditRequest::Toggle::Const, method->isConst } },
                    { "&Static", { MemberEditRequest::Toggle::Static, method->isStatic } },
                    { "&Override", { MemberEditRequest::Toggle::Override, method->isOverride } },
                    { "Pure (&= 0)", { MemberEditRequest::Toggle::Pure, method->isPure } },
                };
                for (const auto& t : toggles) {
                    MemberEditAction a = request(MemberEditRequest::Op::Toggle);
                    a.request.toggle = t.second.first;
                    a.request.on = !t.second.second;
                    add(menu, t.first, a, t.second.second);
                }
                if (!method->definition && !method->isPure && backend->supports(MemberEditRequest::Op::Implement)) {
                    add(menu, "&Implement", request(MemberEditRequest::Op::Implement));
                }
            } else if (method == nullptr && backend->supports(MemberEditRequest::Op::Initializer)) {
                MemberEditAction a = request(MemberEditRequest::Op::Initializer);
                a.ask = MemberEditAction::Ask::Initializer;
                add(menu, "&Initializer...", a);
            }
            if (backend->supports(MemberEditRequest::Op::DocComment)) {
                MemberEditAction comment = request(MemberEditRequest::Op::DocComment);
                comment.ask = MemberEditAction::Ask::Comment;
                add(menu, "Co&mment...", comment);
            }
            add(menu, "&Delete", request(MemberEditRequest::Op::Delete));
            return;
        }
        if (!place.isBand && backend->supports(MemberEditRequest::Op::Rename)) {
            MemberEditAction renameIt = request(MemberEditRequest::Op::Rename);
            renameIt.ask = MemberEditAction::Ask::Rename;
            add(menu, "Re&name Class (F2)", renameIt);
            menu.addChild(new newui::MenuItem("-"))->setSeparator(true);
        }
        // A band adds in its access; the class in its first section (public for a struct or an empty class).
        const classmodel::Access access = place.isBand            ? place.band
                                        : type->accessLevels.empty() ? classmodel::Access::Public
                                                                     : type->accessLevels.front();
        MemberEditAction field = request(MemberEditRequest::Op::AddField);
        field.request.access = access;
        field.ask = MemberEditAction::Ask::AddField;
        add(menu, "Add &Field...", field);
        if (access == classmodel::Access::Readable) {
            return;   // fields only
        }
        MemberEditAction addMethod = request(MemberEditRequest::Op::AddMethod);
        addMethod.request.access = access;
        addMethod.ask = MemberEditAction::Ask::AddMethod;
        add(menu, "Add &Method...", addMethod);
        if (place.isBand || !backend->supports(MemberEditRequest::Op::Implement)) {
            return;
        }
        bool undefined = false;
        for (const classmodel::Method& m : type->methods) {
            undefined = undefined || (!m.definition && !m.isPure && m.origin == classmodel::Origin::Source);
        }
        if (undefined) {
            add(menu, "Implement &All", request(MemberEditRequest::Op::Implement));
        }
        const std::vector<std::pair<std::string, std::string>> bases = backend->overridable(classes, place.classId);
        if (!bases.empty()) {
            newui::MenuItem* over = menu.addChild(new newui::MenuItem("O&verride"));
            MemberEditAction all = request(MemberEditRequest::Op::Override);
            for (const auto& base : bases) {
                MemberEditAction one = request(MemberEditRequest::Op::Override);
                one.request.baseMethodIds = { base.first };
                all.request.baseMethodIds.push_back(base.first);
                add(*over, base.second, one);
            }
            if (bases.size() > 1) {
                over->addChild(new newui::MenuItem("-"))->setSeparator(true);
                add(*over, "&All of Them", all);
            }
        }
    }

    bool needsMemberText(const MemberEditAction& action, MemberText& what)
    {
        switch (action.ask) {
            case MemberEditAction::Ask::Comment: what = MemberText::Comment; return true;
            case MemberEditAction::Ask::FieldType: what = MemberText::FieldType; return true;
            case MemberEditAction::Ask::Signature: what = MemberText::Parameters; return true;
            default: return false;
        }
    }

    std::string currentName(const ClassSnapshot& classes, const MemberEditRequest& request)
    {
        const classmodel::Type* type = classes.find(request.classId);
        if (type == nullptr) {
            return std::string();
        }
        if (request.memberId.empty()) {
            return type->name;
        }
        for (const classmodel::Field& f : type->fields) {
            if (f.id == request.memberId) {
                return f.name;
            }
        }
        for (const classmodel::Method& m : type->methods) {
            if (m.id == request.memberId) {
                return m.name;
            }
        }
        return std::string();
    }

    std::vector<std::string> typeCompletions(const ClassSnapshot& classes, const std::string& typed, std::size_t limit)
    {
        // The word being typed: the last identifier ("std::vector<Sha" -> "Sha"), the rest kept as typed.
        std::size_t start = typed.size();
        while (start > 0 && (std::isalnum(static_cast<unsigned char>(typed[start - 1])) != 0 || typed[start - 1] == '_' ||
                             typed[start - 1] == ':')) {
            --start;
        }
        const std::string head = typed.substr(0, start);
        const std::string word = newui::toLowerCase(typed.substr(start));
        std::vector<std::string> prefixed;
        std::vector<std::string> contained;
        auto offer = [&](const std::string& name) {
            const std::string lower = newui::toLowerCase(name);
            if (word.empty() || lower == word) {
                return;
            }
            if (lower.rfind(word, 0) == 0) {
                prefixed.push_back(head + name);
            } else if (word.size() >= 2 && lower.find(word) != std::string::npos) {
                contained.push_back(head + name);
            }
        };
        for (const auto& entry : classes.types) {
            offer(entry.second->qualifiedName);
        }
        static const char* const builtins[] = { "bool", "char", "double", "float", "int", "long", "short", "unsigned",
                                                "std::size_t", "std::string", "std::wstring", "std::vector", "std::map",
                                                "std::unique_ptr", "std::shared_ptr", "std::optional", "std::uint32_t",
                                                "std::uint64_t", "std::int64_t" };
        for (const char* name : builtins) {
            offer(name);
        }
        std::sort(prefixed.begin(), prefixed.end());
        std::sort(contained.begin(), contained.end());
        prefixed.insert(prefixed.end(), contained.begin(), contained.end());
        if (prefixed.size() > limit) {
            prefixed.resize(limit);
        }
        return prefixed;
    }

    bool askMemberEditText(newui::View* owner, const ClassSnapshot& classes, MemberEditAction& action, const std::string& current)
    {
        const classmodel::Type* type = classes.find(action.request.classId);
        if (type == nullptr) {
            return false;
        }
        MemberEditRequest& r = action.request;
        switch (action.ask) {
            case MemberEditAction::Ask::None: return true;
            case MemberEditAction::Ask::AddField:
            case MemberEditAction::Ask::AddMethod: {
                const bool method = action.ask == MemberEditAction::Ask::AddMethod;
                const std::string where = accessWord(r.access);
                const bool bob = type->language == "bob";
                const std::string example = method ? (bob ? "draw: (at: Point) -> bool" : "void draw(Canvas& canvas) const")
                                                   : (bob ? "count: int32 := 0" : "int count_ = 0");
                const std::string message = "A " + where + (method ? " method of " : " field of ") + type->name + " (\"" + example + "\"):";
                return askText(owner, method ? "Add Method" : "Add Field", message, r.text, false) && !r.text.empty();
            }
            case MemberEditAction::Ask::Initializer: {
                std::string name;
                for (const classmodel::Field& f : type->fields) {
                    if (f.id == r.memberId) {
                        name = f.name;
                        r.text = f.initializer.value_or(std::string());
                    }
                }
                return askText(owner, "Initializer", "The default value of " + name + " (empty for none):", r.text, false);
            }
            case MemberEditAction::Ask::Comment:
                r.text = current;
                return askText(owner, "Comment", "The comment above the declaration (empty for none):", r.text, true);
            case MemberEditAction::Ask::Rename: {
                const std::string name = currentName(classes, r);
                r.text = name;
                return askText(owner, "Rename", "A new name for " + name + ":", r.text, false) && !r.text.empty() && r.text != name;
            }
            case MemberEditAction::Ask::FieldType: {
                r.text = current;
                return askText(owner, "Change Type", "The type of " + currentName(classes, r) + ":", r.text, false) && !r.text.empty() &&
                       r.text != current;
            }
            case MemberEditAction::Ask::Signature: {
                std::vector<std::string> parameters;
                std::size_t start = 0;
                while (start < current.size()) {
                    std::size_t end = current.find('\n', start);
                    end = end == std::string::npos ? current.size() : end;
                    parameters.push_back(current.substr(start, end - start));
                    start = end + 1;
                }
                ChangeSignatureDialog dialog(currentName(classes, r), parameters);
                if (dialog.showModal(owner) != newui::DialogResult::Ok) {
                    return false;
                }
                r.parameters = dialog.parameters();
                return true;
            }
        }
        return false;
    }

    bool accessStep(const classmodel::Type& type, const std::string& memberId, int step, MemberEditRequest& request)
    {
        classmodel::Access current = classmodel::Access::None;
        bool isField = false;
        if (!memberAccess(type, memberId, current, isField)) {
            return false;
        }
        // The levels the language has, whether or not the class has a section for each yet.
        std::vector<classmodel::Access> order = { classmodel::Access::Public, classmodel::Access::Protected, classmodel::Access::Private };
        if (type.language == "bob") {
            order = { classmodel::Access::Public, classmodel::Access::Private };
            if (isField) {
                order.insert(order.begin() + 1, classmodel::Access::Readable);
            }
        }
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (order[i] != current) {
                continue;
            }
            if ((step < 0 && i == 0) || (step > 0 && i + 1 == order.size())) {
                return false;
            }
            request = MemberEditRequest();
            request.op = MemberEditRequest::Op::Access;
            request.classId = type.id;
            request.memberId = memberId;
            request.access = order[step < 0 ? i - 1 : i + 1];
            return true;
        }
        return false;
    }

    bool orderStep(const classmodel::Type& type, const std::string& memberId, int step, MemberEditRequest& request)
    {
        classmodel::Access current = classmodel::Access::None;
        bool isField = false;
        if (!memberAccess(type, memberId, current, isField)) {
            return false;
        }
        // Its own kind in its band, in declaration order.
        std::vector<std::string> band;
        if (isField) {
            for (const classmodel::Field& f : type.fields) {
                if (f.access == current) {
                    band.push_back(f.id);
                }
            }
        } else {
            for (const classmodel::Method& m : type.methods) {
                if (m.access == current) {
                    band.push_back(m.id);
                }
            }
        }
        for (std::size_t i = 0; i < band.size(); ++i) {
            if (band[i] != memberId) {
                continue;
            }
            if ((step < 0 && i == 0) || (step > 0 && i + 1 >= band.size())) {
                return false;
            }
            request = MemberEditRequest();
            request.op = MemberEditRequest::Op::Move;
            request.classId = type.id;
            request.memberId = memberId;
            request.anchorId = band[step < 0 ? i - 1 : i + 1];
            request.after = step > 0;
            return true;
        }
        return false;
    }
}
