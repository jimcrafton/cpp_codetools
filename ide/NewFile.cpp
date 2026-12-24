#include "NewFile.h"

#include <newui/utils.h>
#include <paths/paths.h>

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <limits>

namespace codetools
{
    namespace fs = std::filesystem;

    namespace
    {
        const std::initializer_list<const char*> kHeaderExtensions = {".h", ".hpp", ".hh", ".hxx"};
        const std::initializer_list<const char*> kSourceExtensions = {".cpp", ".cc", ".cxx", ".c"};

        bool hasExtension(const std::string& name, std::initializer_list<const char*> extensions)
        {
            const std::string own = newui::toLowerCase(fs::u8path(name).extension().u8string());
            return std::find(extensions.begin(), extensions.end(), own) != extensions.end();
        }

        std::string withExtension(const std::string& name, const std::string& extension)
        {
            return hasExtension(name, {extension.c_str()}) ? name : name + extension;
        }

        // A name for the document's root: letters, digits and '_' only.
        std::string identifier(const std::string& text)
        {
            std::string out;
            for (const char c : text)
            {
                out += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';
            }
            return out.empty() || std::isdigit(static_cast<unsigned char>(out.front())) != 0 ? "_" + out : out;
        }

        std::string newuiText(const std::string& stem)
        {
            return "{\n"
                   "  type: \"Frame\",\n"
                   "  title: \"" + stem + "\",\n"
                   "  name: \"" + identifier(stem) + "\",\n"
                   "  rootView: {\n"
                   "    type: \"RootView\",\n"
                   "    bounds: { type: \"Rect\", pos: { type: \"Point\", x: 0, y: 0 }, size: { type: \"Size\", width: 640, height: 432 } },\n"
                   "    visible: true,\n"
                   "    name: \"rootview\",\n"
                   "    layout: { type: \"FlexLayout\", orientation: \"Vertical\", crossAxisAlignment: \"Stretch\", spacing: 8, padding: 16 },\n"
                   "    childViews: []\n"
                   "  }\n"
                   "}\n";
        }

        std::string folderKey(const fs::path& path)
        {
            std::string key = newui::toLowerCase(path.lexically_normal().generic_u8string());
            while (!key.empty() && key.back() == '/')
            {
                key.pop_back();
            }
            return key;
        }

        // `inside` is `folder` or below it (folderKey()s).
        bool within(const std::string& inside, const std::string& folder)
        {
            return !folder.empty() && inside.compare(0, folder.size(), folder) == 0 &&
                   (inside.size() == folder.size() || inside[folder.size()] == '/');
        }

        bool takesSources(const cmakemodel::Target& target)
        {
            using cmakemodel::TargetType;
            return target.kind != cmakemodel::ProductKind::Generated && target.type != TargetType::Utility &&
                   target.type != TargetType::InterfaceLibrary && target.type != TargetType::Unknown;
        }
    }

    const std::vector<NewFileKindInfo>& newFileKinds()
    {
        static const std::vector<NewFileKindInfo> kinds = {
            {NewFileKind::SourcePair, "pair", "C++ source and header (.cpp, .h)", ".cpp"},
            {NewFileKind::Header, "header", "C++ header (.h)", ".h"},
            {NewFileKind::Source, "source", "C++ source (.cpp)", ".cpp"},
            {NewFileKind::Newui, "newui", "newui design (.newui)", ".newui"},
            {NewFileKind::Json5, "json5", "JSON5 (.json5)", ".json5"},
            {NewFileKind::Markdown, "markdown", "Markdown (.md)", ".md"},
            {NewFileKind::Plain, "plain", "Plain file (name with its extension)", ""},
        };
        return kinds;
    }

    std::optional<NewFileKind> newFileKindOf(const std::string& id, const std::string& name)
    {
        if (id.empty())
        {
            return hasExtension(name, kHeaderExtensions) ? NewFileKind::Header
                 : hasExtension(name, kSourceExtensions) ? NewFileKind::Source
                 : hasExtension(name, {".newui"}) ? NewFileKind::Newui
                 : hasExtension(name, {".json5"}) ? NewFileKind::Json5
                 : hasExtension(name, {".md"}) ? NewFileKind::Markdown : NewFileKind::Plain;
        }
        for (const NewFileKindInfo& info : newFileKinds())
        {
            if (id == info.id)
            {
                return info.kind;
            }
        }
        return std::nullopt;
    }

    std::vector<NewFileText> newFiles(const NewFileRequest& request)
    {
        const std::string& name = request.name;
        const std::string stem = fs::u8path(name).stem().u8string();
        const auto at = [&request](const std::string& file) { return request.folder / fs::u8path(file); };
        switch (request.kind)
        {
        case NewFileKind::SourcePair:
        {
            // A typed "widget.h" or "widget.hpp" names the pair too, and keeps that extension.
            const bool header = hasExtension(name, kHeaderExtensions);
            const bool source = hasExtension(name, kSourceExtensions);
            const std::string base = header || source ? stem : name;
            const std::string headerName = header ? name : base + ".h";
            return {{at(headerName), "#pragma once\n\n"}, {at(source ? name : base + ".cpp"), "#include \"" + headerName + "\"\n\n"}};
        }
        case NewFileKind::Header:
            return {{at(hasExtension(name, kHeaderExtensions) ? name : name + ".h"), "#pragma once\n\n"}};
        case NewFileKind::Source:
            return {{at(hasExtension(name, kSourceExtensions) ? name : name + ".cpp"), ""}};
        case NewFileKind::Newui:
        {
            const std::string file = withExtension(name, ".newui");
            return {{at(file), newuiText(fs::u8path(file).stem().u8string())}};
        }
        case NewFileKind::Json5:
            return {{at(withExtension(name, ".json5")), "{\n}\n"}};
        case NewFileKind::Markdown:
        {
            const std::string file = withExtension(name, ".md");
            return {{at(file), "# " + fs::u8path(file).stem().u8string() + "\n"}};
        }
        case NewFileKind::Plain:
            break;
        }
        return {{at(name), ""}};
    }

    fs::path sourceOf(const NewFileRequest& request)
    {
        const bool source = request.kind == NewFileKind::SourcePair || request.kind == NewFileKind::Source;
        return source ? newFiles(request).back().path : fs::path();
    }

    std::string checkFileName(const std::string& name)
    {
        if (name.empty())
        {
            return "Type a name.";
        }
        for (const char c : name)
        {
            if (static_cast<unsigned char>(c) < 0x20 || std::string("<>:\"/\\|?*").find(c) != std::string::npos)
            {
                return "A name can't contain < > : \" / \\ | ? *";
            }
        }
        if (name.front() == ' ' || name.back() == ' ' || name.back() == '.')
        {
            return "A name can't start with a space, or end with a space or a dot.";
        }
        // Windows' device names, whatever follows the first dot.
        const std::string device = newui::toLowerCase(name.substr(0, name.find('.')));
        const bool numbered = device.size() == 4 && (device.rfind("com", 0) == 0 || device.rfind("lpt", 0) == 0) && device[3] >= '1' && device[3] <= '9';
        if (numbered || device == "con" || device == "prn" || device == "aux" || device == "nul")
        {
            return "Windows keeps the name " + device + " for itself.";
        }
        return {};
    }

    std::string checkNewFile(const NewFileRequest& request, const fs::path& project)
    {
        const std::string name = checkFileName(request.name);
        if (!name.empty())
        {
            return name;
        }
        if (!request.folder.is_absolute())
        {
            return "Type the folder's full path.";
        }
        const std::wstring folder = request.folder.wstring();
        if (!paths::CheckedPath::check(folder).isLocal() && (project.empty() || !paths::isUnder(folder, project.wstring())))
        {
            return "The folder is not on this computer: " + request.folder.u8string();
        }
        std::error_code ec;
        if (!fs::is_directory(request.folder, ec))
        {
            return "No such folder: " + request.folder.u8string();
        }
        for (const NewFileText& file : newFiles(request))
        {
            if (fs::exists(fs::symlink_status(file.path, ec)))
            {
                return file.path.filename().u8string() + " is already there.";
            }
        }
        return {};
    }

    bool writeNewFiles(const std::vector<NewFileText>& files, std::string& error, std::vector<fs::path>* made)
    {
        std::vector<fs::path> paths;
        const auto fail = [&](const fs::path& path, const std::string& why) {
            error = "Couldn't write " + path.u8string() + ": " + why;
            removeNewFiles(paths);
            return false;
        };
        for (const NewFileText& file : files)
        {
            std::vector<fs::path> missing;   // innermost first
            std::error_code ec;
            for (fs::path folder = file.path.parent_path(); !folder.empty() && !fs::exists(folder, ec) && folder != folder.parent_path(); folder = folder.parent_path())
            {
                missing.push_back(folder);
            }
            for (auto folder = missing.rbegin(); folder != missing.rend(); ++folder)
            {
                if (!fs::create_directory(*folder, ec))
                {
                    return fail(*folder, "Windows error " + std::to_string(ec.value()));
                }
                paths.push_back(*folder);
            }
            const HANDLE handle = ::CreateFileW(file.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
            {
                const DWORD code = ::GetLastError();
                return fail(file.path, code == ERROR_FILE_EXISTS ? std::string("it is already there") : "Windows error " + std::to_string(code));
            }
            paths.push_back(file.path);
            DWORD written = 0;
            const bool ok = ::WriteFile(handle, file.text.data(), static_cast<DWORD>(file.text.size()), &written, nullptr) != FALSE;
            const DWORD code = ::GetLastError();
            ::CloseHandle(handle);
            if (!ok)
            {
                return fail(file.path, "Windows error " + std::to_string(code));
            }
        }
        if (made != nullptr)
        {
            *made = std::move(paths);
        }
        return true;
    }

    void removeNewFiles(const std::vector<fs::path>& made)
    {
        for (auto path = made.rbegin(); path != made.rend(); ++path)
        {
            std::error_code ignored;
            fs::remove(*path, ignored);   // a folder only when nothing else is in it
        }
    }

    TargetChoice targetsFor(const cmakemodel::Model& model, const fs::path& folder)
    {
        struct Rank
        {
            std::string name;
            std::size_t up = 0;      // folders from `folder` to the nearest one above it with files of the target
            std::size_t files = 0;   // how many it has there
        };
        constexpr std::size_t kNowhere = (std::numeric_limits<std::size_t>::max)();

        const fs::path root = fs::u8path(model.sourceDir);
        const auto absolute = [&root](const std::string& path) {
            const fs::path p = fs::u8path(path);
            return p.is_absolute() ? p : root / p;
        };
        const std::string buildDir = model.buildDir.empty() ? std::string() : folderKey(fs::u8path(model.buildDir));

        std::vector<std::string> above;   // the folder, then each one above it
        for (fs::path at = folder.lexically_normal(); !at.empty(); at = at.parent_path())
        {
            above.push_back(folderKey(at));
            if (at == at.parent_path())
            {
                break;
            }
        }

        std::vector<Rank> ranks;
        for (const cmakemodel::Target& target : model.targets)
        {
            // One declared in the build folder is a fetched dependency's.
            if (!takesSources(target) || (target.defined.valid() && within(folderKey(absolute(target.defined.file)), buildDir)))
            {
                continue;
            }
            Rank rank{target.name, kNowhere, 0};
            for (const cmakemodel::SourceFile& source : target.sources)
            {
                if (!source.via.empty() || source.generated)
                {
                    continue;
                }
                const std::string holder = folderKey(absolute(source.path).parent_path());
                const auto found = std::find(above.begin(), above.end(), holder);
                if (found == above.end())
                {
                    continue;
                }
                const std::size_t up = static_cast<std::size_t>(found - above.begin());
                if (up < rank.up)
                {
                    rank.up = up;
                    rank.files = 0;
                }
                rank.files += up == rank.up ? 1 : 0;
            }
            ranks.push_back(std::move(rank));
        }
        std::stable_sort(ranks.begin(), ranks.end(), [](const Rank& a, const Rank& b) {
            return a.up != b.up ? a.up < b.up : a.files > b.files;
        });

        TargetChoice choice;
        for (const Rank& rank : ranks)
        {
            choice.targets.push_back(rank.name);
        }
        if (!ranks.empty() && ranks.front().up == 0)
        {
            choice.suggested = 0;
        }
        return choice;
    }
}
