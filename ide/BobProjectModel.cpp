#include "BobProjectModel.h"

#include "CMakeProjectModel.h"
#include "NewFile.h"

#include <lex/bob_outline.h>
#include <lex/json5_edit.h>

#include <newui/utils.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace fs = std::filesystem;
    namespace bob = build::bob;

    namespace
    {
        ProjectAddPlan refused(std::string why)
        {
            ProjectAddPlan plan;
            plan.refused = std::move(why);
            return plan;
        }

        const char* describe(bob::TargetKind kind)
        {
            switch (kind)
            {
            case bob::TargetKind::Exe: return "executable";
            case bob::TargetKind::Windows: return "Windows executable";
            case bob::TargetKind::Uefi: return "UEFI executable";
            case bob::TargetKind::Freestanding: return "freestanding executable";
            case bob::TargetKind::Lib: return "static library";
            case bob::TargetKind::Dll: return "shared library";
            case bob::TargetKind::BobDll: return "bob shared library";
            }
            return "";
        }

        std::string key(const fs::path& path)
        {
            return newui::toLowerCase(path.lexically_normal().generic_u8string());
        }

        // A unit's name: words of letters, digits and _, joined by dots when `qualified` (core.io).
        std::string checkUnitName(const std::string& name, bool qualified)
        {
            bool start = true;
            for (const char c : name)
            {
                const bool letter = std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
                const bool digit = std::isdigit(static_cast<unsigned char>(c)) != 0;
                if (qualified && c == '.' && !start)
                {
                    start = true;
                    continue;
                }
                if (!letter && (!digit || start))
                {
                    start = true;
                    break;
                }
                start = false;
            }
            if (!start)
            {
                return checkFileName(name);
            }
            return name.empty() ? "Type a name."
                 : qualified ? "A module's name has letters, digits and _ only, and dots between its parts (core.io)."
                             : "The name is also the bob unit's: letters, digits and _ only, not starting with a digit.";
        }

        // Each compiles as it is for its kind.
        std::string starterText(bob::TargetKind kind, const std::string& name)
        {
            switch (kind)
            {
            case bob::TargetKind::Uefi:
                return "program " + name + ", 0.1.0\n{\n    @[extern: \"C\"] msg efi_main: (image: uintptr) table: (systemTable: uintptr) -> uintptr {\n"
                       "        return 0;\n    }\n}\n";
            case bob::TargetKind::Lib:
            case bob::TargetKind::BobDll:
                return "lib " + name + ", 0.1.0\n{\n    interface {\n        msg " + name + "Version -> int64 { return 1; }\n    }\n}\n";
            case bob::TargetKind::Dll:
                return "lib " + name + ", 0.1.0\n{\n    interface {\n        @[extern: \"C\"] msg " + name + "Version -> int32 { return 1; }\n    }\n}\n";
            default:
                return "program " + name + ", 0.1.0\n{\n    msg main: (args: array) -> int32 {\n        return 0;\n    }\n}\n";
            }
        }

        // The start of line `line` (0-based) of the text; its end when there are fewer.
        std::size_t lineStart(const std::wstring& text, std::size_t line)
        {
            std::size_t at = 0;
            for (; line > 0 && at < text.size(); --line)
            {
                const std::size_t end = text.find(L'\n', at);
                at = end == std::wstring::npos ? text.size() : end + 1;
            }
            return at;
        }

        // `import name;` after the unit's last import, else on the line after its header. False, with why.
        bool planImport(const std::wstring& text, const std::string& name, cmakemodel::TextEdit& edit, std::string& why)
        {
            const std::vector<lex::bob::OutlineItem> items = lex::bob::outline(text);
            const auto unit = std::find_if(items.begin(), items.end(), [](const lex::bob::OutlineItem& i) { return i.kind == lex::bob::OutlineKind::Unit; });
            if (unit == items.end())
            {
                why = "the main file has no unit to import into";
                return false;
            }
            std::size_t after = unit->line;
            bool imports = false;
            for (const lex::bob::OutlineItem& child : unit->children)
            {
                if (child.kind == lex::bob::OutlineKind::Import && (!imports || child.endLine > after))
                {
                    after = child.endLine;
                    imports = true;
                }
            }
            const std::size_t from = lineStart(text, after);
            const std::size_t at = lineStart(text, after + 1);
            if (!imports && text.substr(from, at - from).find(L'{') != std::wstring::npos)
            {
                why = "the main file's body starts on its first line: add the import by hand";
                return false;
            }
            const std::wstring newline = text.find(L"\r\n") != std::wstring::npos ? L"\r\n" : L"\n";
            const bool lineBefore = at > 0 && text[at - 1] == L'\n';
            edit = {at, 0, (lineBefore ? std::wstring() : newline) + L"import " + newui::utf8ToWide(name) + L";" + newline};
            return true;
        }
    }

    void BobProjectModel::read(const fs::path& folder)
    {
        folder_ = folder;
        project_ = bob::Project{};
        std::vector<std::string> errors;
        if (!bob::readProject(folder, project_, errors))
        {
            problem_ = errors.empty() ? "bob.json5 can't be read." : errors.front();
            setDescription(nullptr);
            return;
        }
        problem_.clear();

        auto out = std::make_shared<ProjectDescription>();
        out->headings = {{"applications", "Applications", true, {}}, {"libraries", "Libraries", true, {}}};
        const std::string projectFile = (folder / bob::Project::kFile).u8string();
        for (const bob::Target& target : project_.targets)
        {
            ProjectTarget shown;
            shown.name = target.name;
            shown.detail = describe(target.kind);
            // A uefi program runs under QEMU; a freestanding one is started by nothing here.
            shown.role = !bob::isProgramKind(target.kind) ? ProductRole::Library
                       : target.kind == bob::TargetKind::Freestanding ? ProductRole::Other : ProductRole::Program;
            shown.path = target.main.u8string();
            ProjectList modules{"modules", "Modules", true, {}};
            std::vector<bob::BuildUnit> order;
            std::string error;
            if (bob::buildOrder(project_, target, order, error))
            {
                for (const bob::BuildUnit& unit : order)
                {
                    if (!unit.isMain)
                    {
                        modules.items.push_back({ProjectItem::Kind::Link, unit.unit.name, unit.unit.file.filename().u8string(), unit.unit.file.u8string(), 0});
                    }
                }
            }
            else
            {
                modules.items.push_back({ProjectItem::Kind::Note, error, {}, projectFile, 0});
            }
            shown.lists.push_back(std::move(modules));
            shown.runtime.push_back({ProjectItem::Kind::Note, "Builds " + project_.outputOf(project_.profiles.front().name, target).filename().u8string(), {}, {}, 0});
            out->headings[bob::isProgramKind(target.kind) ? 0 : 1].targets.push_back(std::move(shown));
        }
        for (ProjectHeading& heading : out->headings)
        {
            std::sort(heading.targets.begin(), heading.targets.end(), [](const ProjectTarget& a, const ProjectTarget& b) {
                return newui::toLowerCase(a.name) < newui::toLowerCase(b.name);
            });
        }
        setDescription(std::move(out));
    }

    void BobProjectModel::clear()
    {
        folder_.clear();
        project_ = bob::Project{};
        problem_.clear();
        ProjectModel::clear();
    }

    void BobProjectModel::filesChanged()
    {
        if (!folder_.empty())
        {
            read(fs::path(folder_));
        }
    }

    std::vector<ProjectKind> BobProjectModel::kinds(const std::string& heading) const
    {
        const auto free = [this](bool program, const std::string& base) {
            std::string name = base;
            std::error_code ec;
            for (int n = 2; project_.target(name) != nullptr || fs::exists(mainFolder(program) / fs::u8path(name + ".bob"), ec); ++n)
            {
                name = base + std::to_string(n);
            }
            return name;
        };
        if (heading == "applications")
        {
            const std::string name = free(true, "app");
            return {{"exe", "Console program", name}, {"windows", "Windows program", name}, {"uefi", "UEFI program", name}};
        }
        if (heading == "libraries")
        {
            const std::string name = free(false, "library");
            return {{"lib", "Static library", name}, {"dll", "Shared library with a C interface (DLL)", name}, {"bobdll", "Shared library for bob programs (DLL)", name}};
        }
        return {};
    }

    fs::path BobProjectModel::mainFolder(bool program) const
    {
        std::map<std::string, std::size_t> counts;
        std::size_t most = 0;
        std::error_code ec;
        fs::path best = fs::is_directory(folder_ / "src", ec) ? folder_ / "src" : folder_;
        for (const bob::Target& target : project_.targets)
        {
            const fs::path folder = target.main.parent_path();
            const std::string inside = key(folder);
            const std::string root = key(folder_);
            const bool own = inside == root || inside.compare(0, root.size() + 1, root + "/") == 0;
            if (own && bob::isProgramKind(target.kind) == program && ++counts[inside] > most)
            {
                most = counts[inside];
                best = folder;
            }
        }
        return best;
    }

    std::vector<bob::Unit> BobProjectModel::modulesFor(const bob::Target& target) const
    {
        std::vector<fs::path> folders{target.main.parent_path()};
        folders.insert(folders.end(), project_.moduleFolders.begin(), project_.moduleFolders.end());
        std::vector<bob::Unit> out;
        std::set<std::string> seen;
        for (const fs::path& folder : folders)
        {
            std::error_code ec;
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
            {
                if (newui::toLowerCase(it->path().extension().u8string()) != ".bob" || key(it->path()) == key(target.main))
                {
                    continue;
                }
                std::optional<bob::Unit> unit = bob::readUnit(it->path());
                if (unit && (unit->kind == "module" || unit->kind == "lib") && seen.insert(unit->name).second)
                {
                    out.push_back(std::move(*unit));
                }
            }
        }
        std::sort(out.begin(), out.end(), [](const bob::Unit& a, const bob::Unit& b) { return a.name < b.name; });
        return out;
    }

    std::vector<std::string> BobProjectModel::suggestions(const ProjectAdd& where, const std::string& typed) const
    {
        const bob::Target* target = project_.target(where.target);
        if (target == nullptr)
        {
            return {};
        }
        const std::optional<bob::Unit> main = bob::readUnit(target->main);
        std::vector<std::string> names;
        for (const bob::Unit& unit : modulesFor(*target))
        {
            if (!main || std::find(main->imports.begin(), main->imports.end(), unit.name) == main->imports.end())
            {
                names.push_back(unit.name);
            }
        }
        return matching(names, typed);
    }

    ProjectAddPlan BobProjectModel::plan(const ProjectAdd& where, const std::string& name, const cmakemodel::ReadText& read) const
    {
        return where.list.empty() ? planTarget(where, name, read) : planModule(where.target, name, read);
    }

    ProjectAddPlan BobProjectModel::planTarget(const ProjectAdd& where, const std::string& name, const cmakemodel::ReadText& read) const
    {
        const std::string& kindName = where.kind;
        const std::optional<bob::TargetKind> kind = bob::targetKindFrom(kindName);
        if (!kind || folder_.empty())
        {
            return refused("This can't be added here.");
        }
        if (std::string problem = checkUnitName(name, false); !problem.empty())
        {
            return refused(std::move(problem));
        }
        for (const bob::Target& target : project_.targets)
        {
            if (newui::toLowerCase(target.name) == newui::toLowerCase(name))
            {
                return refused("The project has a target " + target.name + " already.");
            }
        }
        if (!where.sources.empty())
        {
            return refused("A bob target has one main file, made with it, and the modules that imports: name those as links, not sources.");
        }
        const fs::path in = where.folder.empty() ? mainFolder(bob::isProgramKind(*kind)) : where.folder.lexically_normal();
        if (key(in) != key(folder_) && key(in).rfind(key(folder_) + "/", 0) != 0)
        {
            return refused("The folder is not in the project: " + in.u8string());
        }
        const fs::path main = in / fs::u8path(name + ".bob");
        const std::string relative = main.lexically_relative(folder_).generic_u8string();
        std::error_code ec;
        if (fs::exists(fs::symlink_status(main, ec)))
        {
            return refused(relative + " is already there.");
        }
        const fs::path file = folder_ / bob::Project::kFile;
        const std::optional<std::wstring> text = read(file);
        std::wstring entry = L"{ name: " + lex::json5::quote(newui::utf8ToWide(name)) + L", main: " + lex::json5::quote(newui::utf8ToWide(relative));
        if (*kind != bob::TargetKind::Exe)
        {
            entry += L", kind: " + lex::json5::quote(newui::utf8ToWide(kindName));
        }
        const std::optional<std::wstring> after = text ? lex::json5::appendValue(*text, {L"targets"}, entry + L" }") : std::nullopt;
        if (!after)
        {
            return refused(text ? "bob.json5 has an error: fix it first." : "bob.json5 can't be read.");
        }
        // Only an insertion, so what follows it is the same text.
        std::size_t same = 0;
        while (same < text->size() && (*text)[same] == (*after)[same])
        {
            ++same;
        }
        std::size_t tail = 0;
        while (tail < text->size() - same && (*text)[text->size() - 1 - tail] == (*after)[after->size() - 1 - tail])
        {
            ++tail;
        }
        std::wstring starter = newui::utf8ToWide(starterText(*kind, name));
        bob::Target added;
        added.name = name;
        added.kind = *kind;
        added.main = main;
        const std::vector<bob::Unit> modules = where.links.empty() ? std::vector<bob::Unit>() : modulesFor(added);
        for (std::size_t i = 0; i < where.links.size(); ++i)
        {
            const std::string& module = where.links[i];
            if (std::find(where.links.begin(), where.links.begin() + static_cast<std::ptrdiff_t>(i), module) != where.links.begin() + static_cast<std::ptrdiff_t>(i))
            {
                continue;
            }
            if (std::none_of(modules.begin(), modules.end(), [&module](const bob::Unit& unit) { return unit.name == module; }))
            {
                return refused("There is no module " + module + " beside " + relative + " or in the project's module folders.");
            }
            cmakemodel::TextEdit import;
            std::string why;
            if (!planImport(starter, module, import, why) || !cmakemodel::applyEdits(starter, {import}))
            {
                return refused(relative + ": " + why);
            }
        }
        ProjectAddPlan plan;
        plan.row = name;
        plan.files.push_back({main, newui::wideToUtf8(starter)});
        plan.edits.push_back({file, {{same, text->size() - same - tail, after->substr(same, after->size() - same - tail)}}});
        plan.open = main;
        return plan;
    }

    ProjectAddPlan BobProjectModel::planModule(const std::string& targetName, const std::string& name, const cmakemodel::ReadText& read) const
    {
        const bob::Target* target = project_.target(targetName);
        if (target == nullptr)
        {
            return refused("The project has no target " + targetName + " any more.");
        }
        if (std::string problem = checkUnitName(name, true); !problem.empty())
        {
            return refused(std::move(problem));
        }
        const std::optional<std::wstring> text = read(target->main);
        if (!text)
        {
            return refused("Can't read " + target->main.u8string());
        }
        const bob::Unit main = bob::unitOf(newui::wideToUtf8(*text), target->main);
        if (std::find(main.imports.begin(), main.imports.end(), name) != main.imports.end())
        {
            return refused(target->main.filename().u8string() + " imports " + name + " already.");
        }
        if (name == main.name)
        {
            return refused("A module can't import itself.");
        }
        ProjectAddPlan plan;
        plan.row = name;
        plan.open = target->main;
        const std::vector<bob::Unit> modules = modulesFor(*target);
        const auto found = std::find_if(modules.begin(), modules.end(), [&name](const bob::Unit& unit) { return unit.name == name; });
        if (found != modules.end())
        {
            bob::Target asTarget;
            asTarget.name = name;
            asTarget.kind = bob::TargetKind::Lib;
            asTarget.main = found->file;
            std::vector<bob::BuildUnit> order;
            std::string error;
            const bool ordered = bob::buildOrder(project_, asTarget, order, error);
            if (ordered && std::any_of(order.begin(), order.end(), [&main](const bob::BuildUnit& unit) { return unit.unit.name == main.name; }))
            {
                return refused(name + " imports " + main.name + ", so " + main.name + " can't import it.");
            }
        }
        else
        {
            const fs::path folder = project_.moduleFolders.empty() ? target->main.parent_path() : project_.moduleFolders.front();
            const fs::path file = folder / fs::u8path(name + ".bob");
            std::error_code ec;
            if (fs::exists(fs::symlink_status(file, ec)))
            {
                return refused(file.u8string() + " is already there, and is not a module of that name.");
            }
            plan.files.push_back({file, "module " + name + ", 0.1.0\n{\n    interface {\n    }\n}\n"});
            plan.open = file;
        }
        cmakemodel::TextEdit edit;
        std::string why;
        if (!planImport(*text, name, edit, why))
        {
            return refused(target->main.filename().u8string() + ": " + why);
        }
        plan.edits.push_back({target->main, {edit}});
        return plan;
    }
}
