#include <cmakemodel/newtarget.h>

#include <lex/utf8.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <map>
#include <set>

namespace cmakemodel
{
    namespace fs = std::filesystem;

    namespace
    {
        // GoogleTest, for a project without it: v1.17.0.
        constexpr const char* kGoogleTestTag = "52eb8108c5bdec04579160ae17225d66034bd723";

        ProjectPlan refused(std::string why)
        {
            ProjectPlan plan;
            plan.refused = std::move(why);
            return plan;
        }

        std::string lowered(std::string text)
        {
            for (char& c : text)
            {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return text;
        }

        fs::path absoluteIn(const Model& model, const std::string& path)
        {
            const fs::path p = fs::u8path(path);
            return (p.is_absolute() ? p : fs::u8path(model.sourceDir) / p).lexically_normal();
        }

        // For comparing folders: '/', case folded (Windows), no '/' at the end.
        std::string folderKey(const fs::path& path)
        {
            std::string key = lowered(path.lexically_normal().generic_u8string());
            while (!key.empty() && key.back() == '/')
            {
                key.pop_back();
            }
            return key;
        }

        // `inside` is `folder` or below it.
        bool within(const fs::path& inside, const fs::path& folder)
        {
            const std::string in = folderKey(inside);
            const std::string at = folderKey(folder);
            return !at.empty() && in.compare(0, at.size(), at) == 0 && (in.size() == at.size() || in[at.size()] == '/');
        }

        bool isLibrary(const Target& target)
        {
            return target.type == TargetType::StaticLibrary || target.type == TargetType::SharedLibrary ||
                   target.type == TargetType::ObjectLibrary || target.type == TargetType::InterfaceLibrary;
        }

        bool sameKind(const Target& target, NewTargetKind kind)
        {
            switch (kind)
            {
            case NewTargetKind::Executable:
                return target.kind == ProductKind::Application;
            case NewTargetKind::GoogleTest:
                return target.kind == ProductKind::Test;
            default:
                return target.kind == ProductKind::Library;
            }
        }

        // A C++ name from the target's: other characters become '_'.
        std::string identifier(const std::string& name)
        {
            std::string out;
            for (const char c : name)
            {
                out += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';
            }
            return std::isdigit(static_cast<unsigned char>(out.front())) != 0 ? "n" + out : out;
        }

        // A GoogleTest suite name, which may not have a '_': my_tests -> MyTests.
        std::string suiteName(const std::string& name)
        {
            std::string out;
            bool upper = true;
            for (const char c : name)
            {
                if (std::isalnum(static_cast<unsigned char>(c)) == 0)
                {
                    upper = true;
                    continue;
                }
                out += upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
                upper = false;
            }
            return out.empty() || std::isdigit(static_cast<unsigned char>(out.front())) != 0 ? "Test" + out : out;
        }

        // What a test links for GoogleTest and its main(): the project's target, or the imported one its tests link; ""
        // when it has neither.
        std::string googleTestLibrary(const Model& model)
        {
            std::string imported;
            for (const Target& target : model.targets)
            {
                if (target.name == "gtest_main")
                {
                    return target.name;
                }
                for (const LinkItem& link : target.links)
                {
                    if (link.kind == LinkKind::Imported && link.name == "GTest::gtest_main")
                    {
                        imported = link.name;
                    }
                }
            }
            return imported;
        }

        // The folders whose CMakeLists.txt the project reads: a target is declared there, or add_subdirectory leads there.
        bool isReached(const Model& model, const fs::path& folder, const ReadText& read)
        {
            const std::string wanted = folderKey(folder);
            const fs::path root = fs::u8path(model.sourceDir);
            for (const Target& target : model.targets)
            {
                if (target.defined.valid() && folderKey(absoluteIn(model, target.defined.file).parent_path()) == wanted)
                {
                    return true;
                }
            }
            std::set<std::string> seen;
            std::vector<fs::path> open{root};
            while (!open.empty())
            {
                const fs::path at = open.back();
                open.pop_back();
                if (!seen.insert(folderKey(at)).second)
                {
                    continue;
                }
                if (folderKey(at) == wanted)
                {
                    return true;
                }
                if (!within(folder, at))
                {
                    continue;   // only the folders on the way
                }
                const std::optional<std::wstring> text = read(at / "CMakeLists.txt");
                if (!text)
                {
                    continue;
                }
                for (const std::wstring& below : CMakeFileEditor(*text).subdirectories())
                {
                    open.push_back((at / fs::path(below)).lexically_normal());
                }
            }
            return false;
        }

        // A CMake argument, in quotes when it needs them.
        std::string argument(const std::string& value)
        {
            if (value.find_first_of(" \t()#\";\\$") == std::string::npos)
            {
                return value;
            }
            std::string out = "\"";
            for (const char c : value)
            {
                if (c == '"' || c == '\\' || c == '$')
                {
                    out += '\\';
                }
                out += c;
            }
            return out + "\"";
        }

        bool isCompiled(const fs::path& path)
        {
            const std::string extension = lowered(path.extension().u8string());
            return extension == ".cpp" || extension == ".cc" || extension == ".cxx" || extension == ".c";
        }

        // `files`: the target's sources. `links` are written with the test's own, or after the declaration.
        std::string cmakeText(const Model& model, const NewTarget& target, const std::vector<NewFile>& files)
        {
            const std::string& name = target.name;
            std::string sources;
            for (const NewFile& file : files)
            {
                sources += "\n    " + argument(file.path.lexically_relative(target.folder).generic_u8string());
            }
            sources += ")\n";
            std::string links;
            for (const std::string& link : target.links)
            {
                links += " " + link;
            }
            const std::string linked = links.empty() ? std::string() : "target_link_libraries(" + name + " PRIVATE" + links + ")\n";
            switch (target.kind)
            {
            case NewTargetKind::Executable:
                return "add_executable(" + name + sources + linked;
            case NewTargetKind::StaticLibrary:
                return "add_library(" + name + " STATIC" + sources +
                       "target_include_directories(" + name + " PUBLIC \"${CMAKE_CURRENT_SOURCE_DIR}\")\n" + linked;
            case NewTargetKind::SharedLibrary:
                return "add_library(" + name + " SHARED" + sources +
                       "target_include_directories(" + name + " PUBLIC \"${CMAKE_CURRENT_SOURCE_DIR}\")\n" + linked +
                       "# Every function is exported; MSVC makes no import library when none is.\n"
                       "set_target_properties(" + name + " PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)\n";
            case NewTargetKind::GoogleTest:
                break;
            }
            std::string library = googleTestLibrary(model);
            std::string text;
            if (library.empty())
            {
                library = "GTest::gtest_main";
                text = std::string("# GoogleTest 1.17.0, downloaded when this is first configured.\n"
                                   "include(FetchContent)\n"
                                   "set(gtest_force_shared_crt ON CACHE BOOL \"\" FORCE)\n"
                                   "set(INSTALL_GTEST OFF CACHE BOOL \"\" FORCE)\n"
                                   "FetchContent_Declare(googletest\n"
                                   "    GIT_REPOSITORY https://github.com/google/googletest.git\n"
                                   "    GIT_TAG ") + kGoogleTestTag + ")\n"
                       "FetchContent_MakeAvailable(googletest)\n\n";
            }
            else if (library != "gtest_main")
            {
                text = "find_package(GTest REQUIRED)\n\n";   // imported targets are known only below where they were found
            }
            return text + "add_executable(" + name + sources +
                   "target_compile_features(" + name + " PRIVATE cxx_std_17)\n"
                   "target_link_libraries(" + name + " PRIVATE " + library + links + ")\n";
        }

        // The starter files; the first is the one to open.
        std::vector<NewFile> starterFiles(const NewTarget& target)
        {
            const auto at = [&target](const std::string& file) { return target.folder / fs::u8path(file); };
            const std::string& name = target.name;
            switch (target.kind)
            {
            case NewTargetKind::Executable:
                return {{at("main.cpp"), "#include <iostream>\n\nint main()\n{\n    std::cout << \"" + name + "\\n\";\n    return 0;\n}\n"}};
            case NewTargetKind::GoogleTest:
                return {{at(name + ".cpp"), "#include <gtest/gtest.h>\n\nTEST(" + suiteName(name) + ", Works)\n{\n    EXPECT_EQ(1 + 1, 2);\n}\n"}};
            default:
                break;
            }
            const std::string function = "int " + identifier(name) + "_version()";
            return {{at(name + ".cpp"), "#include \"" + name + ".h\"\n\n" + function + "\n{\n    return 1;\n}\n"},
                    {at(name + ".h"), "#pragma once\n\n" + function + ";\n"}};
        }

        // Whether `from` needs `to` to build, directly or not.
        bool needs(const Model& model, const std::string& from, const std::string& to)
        {
            std::set<std::string> seen;
            std::vector<std::string> open{from};
            while (!open.empty())
            {
                const std::string name = open.back();
                open.pop_back();
                if (name == to)
                {
                    return true;
                }
                const Target* target = seen.insert(name).second ? model.find(name) : nullptr;
                if (target == nullptr)
                {
                    continue;
                }
                open.insert(open.end(), target->dependencies.begin(), target->dependencies.end());
                for (const LinkItem& link : target->links)
                {
                    if (link.kind == LinkKind::Target)
                    {
                        open.push_back(link.name);
                    }
                }
            }
            return false;
        }

        std::string outputFolder(const Model& model, const Target& target)
        {
            const fs::path build = fs::u8path(model.buildDir);
            for (const std::string& artifact : target.artifacts)
            {
                if (lowered(fs::u8path(artifact).extension().u8string()) == ".exe" || lowered(fs::u8path(artifact).extension().u8string()) == ".dll")
                {
                    return folderKey((build / fs::u8path(artifact)).parent_path());
                }
            }
            return {};
        }
    }

    bool isExternal(const Model& model, const Target& target)
    {
        if (target.directory.compare(0, 9, "3rdparty/") == 0)
        {
            return true;
        }
        if (!target.defined.valid())
        {
            return false;
        }
        const fs::path file = absoluteIn(model, target.defined.file);
        return !within(file, fs::u8path(model.sourceDir)) || (!model.buildDir.empty() && within(file, fs::u8path(model.buildDir)));
    }

    bool hasGoogleTest(const Model& model)
    {
        return !googleTestLibrary(model).empty();
    }

    fs::path folderForNewTarget(const Model& model, NewTargetKind kind, const std::string& name)
    {
        const fs::path root = fs::u8path(model.sourceDir).lexically_normal();
        std::map<std::string, std::size_t> declared;   // how many targets each folder declares
        for (const Target& target : model.targets)
        {
            if (target.defined.valid() && target.kind != ProductKind::Generated && !isExternal(model, target))
            {
                ++declared[folderKey(absoluteIn(model, target.defined.file).parent_path())];
            }
        }
        // Beside a target with a folder of its own, else in the folder that declares several.
        std::map<std::string, std::pair<std::size_t, fs::path>> votes;
        for (const Target& target : model.targets)
        {
            if (!target.defined.valid() || !sameKind(target, kind) || isExternal(model, target))
            {
                continue;
            }
            fs::path folder = absoluteIn(model, target.defined.file).parent_path();
            if (declared[folderKey(folder)] == 1 && folderKey(folder) != folderKey(root))
            {
                folder = folder.parent_path();
            }
            auto& vote = votes[folderKey(folder)];
            ++vote.first;
            vote.second = folder;
        }
        fs::path best = root;
        std::size_t most = 0;
        for (const auto& [key, vote] : votes)
        {
            if (vote.first > most)
            {
                most = vote.first;
                best = vote.second;
            }
        }
        return best / fs::u8path(name);
    }

    std::string checkTargetName(const Model& model, const std::string& name)
    {
        if (name.empty())
        {
            return "Type a name.";
        }
        const bool allowed = std::all_of(name.begin(), name.end(), [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-' || c == '.' || c == '+';
        });
        if (!allowed || (std::isalnum(static_cast<unsigned char>(name.front())) == 0 && name.front() != '_') || name.back() == '.')
        {
            return "A target's name has letters, digits, _ - . and + only, and starts with a letter, a digit or _.";
        }
        static const std::set<std::string> kReserved = {"all", "all_build", "clean", "depend", "edit_cache", "experimental", "help", "install",
                                                        "nightly", "package", "package_source", "preinstall", "rebuild_cache", "run_tests",
                                                        "test", "zero_check"};
        const std::string key = lowered(name);
        if (kReserved.count(key) != 0)
        {
            return "CMake keeps the name " + name + " for itself.";
        }
        for (const Target& target : model.targets)
        {
            if (lowered(target.name) == key)   // their files would collide on Windows whatever the case
            {
                return "The project has a target " + target.name + " already.";
            }
        }
        return {};
    }

    namespace
    {
        // Why `item` can't be what a target links; "" when it can.
        std::string checkLinkItem(const Model& model, const std::string& item)
        {
            const bool allowed = !item.empty() && std::all_of(item.begin(), item.end(), [](char c) {
                return std::isalnum(static_cast<unsigned char>(c)) != 0 || std::string("_-.+:").find(c) != std::string::npos;
            });
            if (!allowed || item.front() == '-')
            {
                return item.empty() ? "Type a library's name." : "That is not a library's name.";
            }
            const Target* library = model.find(item);
            return library != nullptr && !isLibrary(*library) ? item + " is not a library." : std::string();
        }

        // A program's folder gets a copy of a DLL it links.
        std::string copyCommand(const std::string& target, const std::string& library)
        {
            return "add_custom_command(TARGET " + target + " POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different\n"
                   "    \"$<TARGET_FILE:" + library + ">\" \"$<TARGET_FILE_DIR:" + target + ">\")";
        }
    }

    ProjectPlan planNewTarget(const Model& model, const NewTarget& target, const ReadText& read)
    {
        if (std::string problem = checkTargetName(model, target.name); !problem.empty())
        {
            return refused(std::move(problem));
        }
        const fs::path root = fs::u8path(model.sourceDir).lexically_normal();
        if (!target.folder.is_absolute() || !within(target.folder, root) || folderKey(target.folder) == folderKey(root))
        {
            return refused("The folder is not in the project: " + target.folder.u8string());
        }
        std::error_code ec;
        if (fs::exists(fs::symlink_status(target.folder, ec)))
        {
            return refused("The folder " + target.folder.lexically_relative(root).generic_u8string() + " is already there.");
        }
        // The nearest CMakeLists.txt above that the project reads takes the add_subdirectory.
        fs::path above = target.folder.parent_path();
        std::optional<std::wstring> text;
        while (true)
        {
            text = read(above / "CMakeLists.txt");
            if ((text && isReached(model, above, read)) || folderKey(above) == folderKey(root))
            {
                break;
            }
            above = above.parent_path();
        }
        const fs::path list = above / "CMakeLists.txt";
        if (!text)
        {
            return refused("Can't read " + list.u8string());
        }
        const EditPlan edit = CMakeFileEditor(*text).addSubdirectory(target.folder.lexically_relative(above).generic_wstring());
        if (edit.status != EditStatus::Changed)
        {
            return refused(list.lexically_relative(root).generic_u8string() + (edit.line > 0 ? "(" + std::to_string(edit.line) + ")" : std::string()) +
                           ": " + lex::wideToUtf8(edit.reason));
        }
        const std::vector<NewFile> starters = starterFiles(target);
        std::vector<NewFile> sources;
        for (NewFile source : target.sources)
        {
            source.path = source.path.lexically_normal();
            const auto same = [&source](const NewFile& other) { return folderKey(other.path) == folderKey(source.path); };
            if (std::any_of(sources.begin(), sources.end(), same))
            {
                continue;
            }
            if (!source.path.is_absolute() || !within(source.path, root) || same({target.folder / "CMakeLists.txt", {}}))
            {
                return refused("Not a source of the project: " + source.path.u8string());
            }
            const fs::file_status there = fs::symlink_status(source.path, ec);
            if (fs::exists(there) && !fs::is_regular_file(source.path, ec))
            {
                return refused("Not a file: " + source.path.u8string());
            }
            const auto starter = std::find_if(starters.begin(), starters.end(), same);
            source.text = starter != starters.end() ? starter->text : source.text;
            sources.push_back(std::move(source));
        }
        if (sources.empty())
        {
            sources = starters;
        }
        if (std::none_of(sources.begin(), sources.end(), [](const NewFile& file) { return isCompiled(file.path); }))
        {
            return refused("A target needs a source to compile (.cpp, .cc, .cxx or .c).");
        }
        std::string copies;
        for (const std::string& item : target.links)
        {
            if (std::string problem = checkLinkItem(model, item); !problem.empty())
            {
                return refused(std::move(problem));
            }
            const Target* library = model.find(item);
            const bool program = target.kind == NewTargetKind::Executable || target.kind == NewTargetKind::GoogleTest;
            if (program && library != nullptr && library->type == TargetType::SharedLibrary)
            {
                copies += copyCommand(target.name, item) + "\n";
            }
        }
        ProjectPlan plan;
        plan.open = sources.front().path;
        for (const NewFile& source : sources)
        {
            if (!fs::exists(fs::symlink_status(source.path, ec)))
            {
                plan.files.push_back(source);
            }
        }
        plan.files.push_back({target.folder / "CMakeLists.txt", cmakeText(model, target, sources) + copies});
        plan.edits.push_back({list, edit.edits});
        return plan;
    }

    std::vector<std::string> linkableLibraries(const Model& model, const std::string& target)
    {
        const Target* to = model.find(target);
        std::vector<std::string> out;
        for (const Target& library : model.targets)
        {
            if (to == nullptr || !isLibrary(library) || library.kind == ProductKind::Generated || isExternal(model, library) || needs(model, library.name, target))
            {
                continue;
            }
            const bool linked = std::any_of(to->links.begin(), to->links.end(), [&library](const LinkItem& link) { return link.name == library.name; });
            if (!linked)
            {
                out.push_back(library.name);
            }
        }
        std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return lowered(a) < lowered(b); });
        return out;
    }

    ProjectPlan planNewLink(const Model& model, const std::string& target, const std::string& item, const ReadText& read)
    {
        if (std::string problem = checkLinkItem(model, item); !problem.empty())
        {
            return refused(std::move(problem));
        }
        const Target* to = model.find(target);
        const Target* library = model.find(item);
        if (library != nullptr && needs(model, item, target))
        {
            return refused(item == target ? "A target can't link itself." : item + " needs " + target + ", so " + target + " can't link it.");
        }
        const FileEditPlan link = planAddLink(model, target, item, LinkScope::Private, read);
        if (link.plan.status != EditStatus::Changed)
        {
            return refused(lex::wideToUtf8(link.plan.reason));
        }
        ProjectPlan plan;
        plan.edits.push_back({link.file, link.plan.edits});
        const bool copies = to != nullptr && to->type == TargetType::Executable && library != nullptr && library->type == TargetType::SharedLibrary &&
                            outputFolder(model, *to) != outputFolder(model, *library);
        if (!copies)
        {
            return plan;
        }
        // Planned on the text with the link in, so the copy goes after it; both become one edit of the span they changed.
        const std::optional<std::wstring> before = read(link.file);
        std::wstring after = before.value_or(std::wstring());
        if (!before || !applyEdits(after, link.plan.edits))
        {
            return refused("Can't read " + link.file.u8string());
        }
        const EditPlan copy = CMakeFileEditor(after).addCommandFor(
            lex::utf8ToWide(target),
            lex::utf8ToWide(copyCommand(target, item)),
            static_cast<std::uint32_t>(to->defined.line));
        if (copy.status != EditStatus::Changed || !applyEdits(after, copy.edits))
        {
            return refused(lex::wideToUtf8(copy.reason));
        }
        std::size_t same = 0;
        while (same < before->size() && same < after.size() && (*before)[same] == after[same])
        {
            ++same;
        }
        std::size_t tail = 0;
        while (tail < before->size() - same && tail < after.size() - same && (*before)[before->size() - 1 - tail] == after[after.size() - 1 - tail])
        {
            ++tail;
        }
        plan.edits.back().edits = {{same, before->size() - same - tail, after.substr(same, after.size() - same - tail)}};
        return plan;
    }
}
