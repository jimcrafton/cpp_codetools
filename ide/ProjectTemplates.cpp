#include "ProjectTemplates.h"

#include "StateFile.h"

#include <cmakemodel/newtarget.h>
#include <lex/json5_edit.h>
#include <paths/paths.h>

#include <json5/json5_input.hpp>
#include <json5/json5_reflect.hpp>

#include <newui/utils.h>

#include <algorithm>
#include <cctype>
#include <map>

JSON5_CLASS(codetools::TemplateOption, id, label, folder)
JSON5_CLASS(codetools::TemplateLocal, label, name, variable, files)
JSON5_CLASS(codetools::ProjectTemplate, name, description, order, names, base, open, run, taken, option, local)

namespace codetools
{
    namespace fs = std::filesystem;

    namespace
    {
        // Letters, digits and _, not starting with a digit: a bob unit's name, a C++ identifier, a {{word}}.
        bool isWord(const std::string& text)
        {
            const bool letters = std::all_of(text.begin(), text.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; });
            return letters && !text.empty() && std::isdigit(static_cast<unsigned char>(text.front())) == 0;
        }

        // A path that stays below the folder it is put in.
        bool staysInside(const fs::path& path)
        {
            return !path.empty() && !path.has_root_path() && std::none_of(path.begin(), path.end(), [](const fs::path& part) { return part == ".."; });
        }

        std::string identifier(const std::string& name)
        {
            std::string out;
            for (const char c : name)
            {
                out += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';
            }
            return isWord(out) ? out : "n" + out;
        }

        // What the placeholders of one project stand for.
        struct Values
        {
            std::map<std::string, std::string> words;
            std::string optionId;
            bool option = false;
        };

        // `text` with its {{word}}s replaced. False, with the word, for one that means nothing.
        bool fill(const std::string& text, const Values& values, std::string& out, std::string& unknown)
        {
            out.clear();
            std::size_t at = 0;
            while (at < text.size())
            {
                const std::size_t open = text.find("{{", at);
                const std::size_t close = open == std::string::npos ? open : text.find("}}", open + 2);
                if (close == std::string::npos)
                {
                    break;
                }
                const std::string word = text.substr(open + 2, close - open - 2);
                if (!isWord(word))
                {
                    out.append(text, at, open + 1 - at);   // braces of the language's own
                    at = open + 1;
                    continue;
                }
                const auto value = values.words.find(word);
                if (value == values.words.end())
                {
                    unknown = word;
                    return false;
                }
                out.append(text, at, open - at);
                out += value->second;
                at = close + 2;
            }
            out.append(text, at, std::string::npos);
            return true;
        }

        // The lines the option leaves, with the line endings made '\n' (a checkout may have changed them), then filled in.
        bool fillFile(const std::string& text, const Values& values, std::string& out, std::string& unknown)
        {
            const std::string marker = "{{if ";
            std::string kept;
            std::size_t at = 0;
            while (at < text.size())
            {
                const std::size_t end = text.find('\n', at);
                std::string line = text.substr(at, end == std::string::npos ? end : end + 1 - at);
                at += line.size();
                if (line.size() >= 2 && line.compare(line.size() - 2, 2, "\r\n") == 0)
                {
                    line.erase(line.size() - 2, 1);
                }
                const std::size_t close = line.compare(0, marker.size(), marker) == 0 ? line.find("}}") : std::string::npos;
                if (close != std::string::npos)
                {
                    const std::string id = line.substr(marker.size(), close - marker.size());
                    if (id.empty() || id != values.optionId)
                    {
                        unknown = "if " + id;
                        return false;
                    }
                    if (!values.option)
                    {
                        continue;
                    }
                    line.erase(0, close + 2);
                }
                kept += line;
            }
            return fill(kept, values, out, unknown);
        }

        Values valuesFor(const ProjectTemplate& from, const NewProjectRequest& request)
        {
            Values values;
            values.words = {{"name", request.name}, {"ident", identifier(request.name)}};
            values.optionId = from.option.id;
            values.option = request.option;
            return values;
        }

        // What is wrong with a template's own description; "" when nothing.
        std::string checkTemplate(const ProjectTemplate& t)
        {
            if (t.name.empty())
            {
                return "it has no name";
            }
            if (t.names != ProjectTemplate::kCMakeNames && t.names != ProjectTemplate::kBobNames)
            {
                return "names must be \"cmake\" or \"bob\"";
            }
            if (!staysInside(fs::u8path(t.open)))
            {
                return "open must be one of its files";
            }
            if (!t.base.empty() && (t.base.front() != '_' || !checkFileName(t.base).empty()))
            {
                return "base must be a folder beside it whose name starts with _";
            }
            std::error_code ec;
            if (!t.base.empty() && !fs::is_directory(t.folder.parent_path() / fs::u8path(t.base), ec))
            {
                return "there is no folder " + t.base + " beside it";
            }
            if (!t.option.id.empty() && (!isWord(t.option.id) || t.option.label.empty() || !staysInside(fs::u8path(t.option.folder))))
            {
                return "option needs an id, a label and a folder in the template";
            }
            if (!t.local.label.empty() && (t.names != ProjectTemplate::kCMakeNames || !isWord(t.local.variable) || t.local.files.empty() ||
                                           !std::all_of(t.local.files.begin(), t.local.files.end(), [](const std::string& file) { return staysInside(fs::u8path(file)); })))
            {
                return "local needs a CMake variable and the files the folder has";
            }
            return {};
        }

        // CMakeUserPresets.json: the project's presets again, with `variable` set to `folder`.
        std::string userPresets(const std::string& variable, const fs::path& folder)
        {
            std::string path;
            for (const char c : folder.lexically_normal().generic_u8string())
            {
                path += c == '$' ? std::string("${dollar}") : std::string(1, c);
            }
            const std::string value = newui::wideToUtf8(lex::json5::quote(newui::utf8ToWide(path)));
            std::string configure;
            std::string build;
            for (const auto& [name, label] : {std::pair<const char*, const char*>{"debug", "Debug"}, {"release", "Release"}})
            {
                const std::string comma = configure.empty() ? "" : ",\n";
                const std::string id = std::string(name) + "-local";
                const std::string shown = std::string(label) + " (local)";
                configure += comma + "    {\n      \"name\": \"" + id + "\",\n      \"displayName\": \"" + shown + "\",\n      \"inherits\": \"" + name +
                             "\",\n      \"cacheVariables\": { \"" + variable + "\": " + value + " }\n    }";
                build += comma + "    { \"name\": \"" + id + "\", \"displayName\": \"" + shown + "\", \"configurePreset\": \"" + id + "\" }";
            }
            return "{\n  \"version\": 3,\n  \"configurePresets\": [\n" + configure + "\n  ],\n  \"buildPresets\": [\n" + build + "\n  ]\n}\n";
        }

        // The files under `root`, in name order, added to `out`. Links are not followed.
        bool addFiles(const fs::path& root, const ProjectTemplate& from, const NewProjectRequest& request, std::vector<NewFileText>& out, std::string& error)
        {
            const Values values = valuesFor(from, request);
            std::vector<fs::path> paths;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            {
                if (it->is_symlink(ec) || !it->is_regular_file(ec))
                {
                    continue;
                }
                const fs::path relative = it->path().lexically_relative(root);
                const bool ofOption = !from.option.id.empty() && paths::isUnder(it->path().wstring(), (root / fs::u8path(from.option.folder)).wstring());
                if (relative == ProjectTemplate::kDescription || (ofOption && !request.option))
                {
                    continue;
                }
                if (paths.size() >= ProjectTemplate::kMaxFiles || it->file_size(ec) > ProjectTemplate::kMaxFileBytes)
                {
                    error = "the template is too large";
                    return false;
                }
                paths.push_back(it->path());
            }
            if (ec)
            {
                error = "can't read " + root.u8string();
                return false;
            }
            std::sort(paths.begin(), paths.end());
            for (const fs::path& path : paths)
            {
                const std::string relative = path.lexically_relative(root).generic_u8string();
                std::string text;
                std::string to;
                std::string filled;
                std::string unknown;
                if (!statefile::read(path, text))
                {
                    error = "can't read " + relative;
                    return false;
                }
                const bool binary = text.find('\0') != std::string::npos;
                if (!fill(relative, values, to, unknown) || (!binary && !fillFile(text, values, filled, unknown)))
                {
                    error = relative + " has {{" + unknown + "}}, which means nothing here";
                    return false;
                }
                const fs::path target = (request.folder() / fs::u8path(to)).make_preferred();
                if (std::any_of(out.begin(), out.end(), [&target](const NewFileText& file) {
                        return newui::toLowerCase(file.path.u8string()) == newui::toLowerCase(target.u8string());
                    }))
                {
                    error = "it has " + to + " twice";
                    return false;
                }
                out.push_back({target, binary ? std::move(text) : std::move(filled)});
            }
            return true;
        }
    }

    std::vector<ProjectTemplate> readTemplates(const fs::path& root, std::vector<std::string>& problems)
    {
        std::vector<ProjectTemplate> out;
        std::error_code ec;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        {
            const std::string folder = it->path().filename().u8string();
            if (!it->is_directory(ec) || folder.empty() || folder.front() == '_')
            {
                continue;
            }
            ProjectTemplate read;
            std::string text;
            std::string problem;
            if (!statefile::read(it->path() / ProjectTemplate::kDescription, text))
            {
                problem = "it has no template.json5";
            }
            else if (json5::from_string(text, read))
            {
                problem = "template.json5 is not right (JSON5, with text for name, description, names, base and open)";
            }
            else
            {
                read.folder = it->path();
                problem = checkTemplate(read);
            }
            if (!problem.empty())
            {
                problems.push_back("template " + it->path().u8string() + " is left out: " + problem);
                continue;
            }
            out.push_back(std::move(read));
        }
        std::sort(out.begin(), out.end(), [](const ProjectTemplate& a, const ProjectTemplate& b) {
            return a.order != b.order ? a.order < b.order : newui::toLowerCase(a.name) < newui::toLowerCase(b.name);
        });
        return out;
    }

    std::string checkNewProject(const ProjectTemplate& from, const NewProjectRequest& request)
    {
        if (std::string problem = checkFileName(request.name); !problem.empty())
        {
            return problem;
        }
        if (from.names == ProjectTemplate::kBobNames && !isWord(request.name))
        {
            return "The name is also the bob unit's: letters, digits and _ only, not starting with a digit.";
        }
        if (from.names == ProjectTemplate::kCMakeNames)
        {
            if (std::string problem = cmakemodel::checkTargetName(cmakemodel::Model{}, request.name); !problem.empty())
            {
                return problem;
            }
            const std::string lower = newui::toLowerCase(request.name);
            if (request.option && (lower == "gtest" || lower == "gmock" || lower == "gtest_main" || lower == "gmock_main"))
            {
                return "GoogleTest has a target " + lower + " already.";
            }
            if (std::any_of(from.taken.begin(), from.taken.end(), [&lower](const std::string& name) { return newui::toLowerCase(name) == lower; }))
            {
                return "The project has a target " + request.name + " of its own.";
            }
        }
        if (!request.location.is_absolute())
        {
            return "Type the location's full path.";
        }
        if (!paths::CheckedPath::check(request.location.wstring()).isLocal())
        {
            return "The location is not on this computer: " + request.location.u8string();
        }
        std::error_code ec;
        if (!fs::is_directory(request.location, ec))
        {
            return "No such folder: " + request.location.u8string();
        }
        const fs::path folder = request.folder();
        if (fs::exists(fs::symlink_status(folder, ec)) && (!fs::is_directory(fs::symlink_status(folder, ec)) || !fs::is_empty(folder, ec)))
        {
            return folder.u8string() + " is already there, and not empty.";
        }
        if (!from.local.label.empty() && !request.local.empty())
        {
            const std::string local = request.local.u8string();
            if (!request.local.is_absolute())
            {
                return "Type the full path of the " + from.local.name + " folder.";
            }
            if (!paths::CheckedPath::check(request.local.wstring()).isLocal())
            {
                return "The " + from.local.name + " folder is not on this computer: " + local;
            }
            if (std::none_of(from.local.files.begin(), from.local.files.end(),
                             [&](const std::string& file) { return fs::exists(request.local / fs::u8path(file), ec); }))
            {
                return local + " has no " + from.local.files.front() + ".";
            }
        }
        return {};
    }

    bool newProjectFiles(const ProjectTemplate& from, const NewProjectRequest& request, NewProject& out, std::string& error)
    {
        out = NewProject{};
        if (!from.base.empty() && !addFiles(from.folder.parent_path() / fs::u8path(from.base), from, request, out.files, error))
        {
            return false;
        }
        if (!addFiles(from.folder, from, request, out.files, error))
        {
            return false;
        }
        std::string open;
        std::string unknown;
        if (fill(from.open, valuesFor(from, request), open, unknown))
        {
            out.open = (request.folder() / fs::u8path(open)).make_preferred();
        }
        if (std::none_of(out.files.begin(), out.files.end(), [&out](const NewFileText& file) { return file.path == out.open; }))
        {
            error = "it has no file " + from.open + " to open";
            return false;
        }
        if (!fill(from.run, valuesFor(from, request), out.target, unknown))
        {
            error = "run has {{" + unknown + "}}, which means nothing here";
            return false;
        }
        if (!from.local.label.empty() && !request.local.empty())
        {
            const fs::path presets = request.folder() / ProjectTemplate::kUserPresets;
            if (std::any_of(out.files.begin(), out.files.end(), [&presets](const NewFileText& file) { return file.path == presets; }))
            {
                error = std::string("it has a ") + ProjectTemplate::kUserPresets + " already";
                return false;
            }
            out.files.push_back({presets, userPresets(from.local.variable, request.local)});
            out.preset = "debug-local";
        }
        return true;
    }
}
