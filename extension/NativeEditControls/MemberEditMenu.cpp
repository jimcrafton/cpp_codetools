#include "MemberEditMenu.h"

#include "ExplorerClasses.h"

#include <newui/menus.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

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
            dialog.setText(newui::utf8ToWide(text));
            const bool ok = dialog.showModal(owner) == newui::DialogResult::Ok;
            text = newui::wideToUtf8(dialog.text());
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
            for (classmodel::Access level : type->accessLevels) {
                if (level == current) {
                    continue;
                }
                MemberEditAction a = request(MemberEditRequest::Op::Access);
                a.request.access = level;
                add(menu, level == classmodel::Access::Public      ? "Make &Public"
                          : level == classmodel::Access::Protected ? "Make P&rotected"
                                                                    : "Make Pri&vate",
                    a);
            }
            menu.addChild(new newui::MenuItem("-"))->setSeparator(true);
            const classmodel::Method* method = nullptr;
            for (const classmodel::Method& m : type->methods) {
                method = m.id == place.memberId ? &m : method;
            }
            if (method != nullptr) {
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
                if (!method->definition && !method->isPure) {
                    add(menu, "&Implement", request(MemberEditRequest::Op::Implement));
                }
            } else {
                MemberEditAction a = request(MemberEditRequest::Op::Initializer);
                a.ask = MemberEditAction::Ask::Initializer;
                add(menu, "&Initializer...", a);
            }
            MemberEditAction comment = request(MemberEditRequest::Op::DocComment);
            comment.ask = MemberEditAction::Ask::Comment;
            add(menu, "Co&mment...", comment);
            add(menu, "&Delete", request(MemberEditRequest::Op::Delete));
            return;
        }
        // A band adds in its access; the class in its first section (public for a struct or an empty class).
        const classmodel::Access access = place.isBand            ? place.band
                                        : type->accessLevels.empty() ? classmodel::Access::Public
                                                                     : type->accessLevels.front();
        MemberEditAction field = request(MemberEditRequest::Op::AddField);
        field.request.access = access;
        field.ask = MemberEditAction::Ask::AddField;
        add(menu, "Add &Field...", field);
        MemberEditAction addMethod = request(MemberEditRequest::Op::AddMethod);
        addMethod.request.access = access;
        addMethod.ask = MemberEditAction::Ask::AddMethod;
        add(menu, "Add &Method...", addMethod);
        if (place.isBand) {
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

    bool askMemberEditText(newui::View* owner, const ClassSnapshot& classes, MemberEditAction& action, const std::string& comment)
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
                const std::string message = "A " + where + (method ? " method of " : " field of ") + type->name +
                                            (method ? " (\"void draw(Canvas& canvas) const\"):" : " (\"int count_ = 0\"):");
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
                r.text = comment;
                return askText(owner, "Comment", "The comment above the declaration (empty for none):", r.text, true);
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
        // Public, protected, private: the levels C++ has, whether or not the class has a section for each yet.
        const classmodel::Access order[] = { classmodel::Access::Public, classmodel::Access::Protected, classmodel::Access::Private };
        for (std::size_t i = 0; i < 3; ++i) {
            if (order[i] != current) {
                continue;
            }
            if ((step < 0 && i == 0) || (step > 0 && i == 2)) {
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
