#include "ProfilingBuild.h"

#include "../StateFile.h"

#include <build/cmakebackend.h>
#include <dbg/codeview.h>
#include <lex/json5_edit.h>

#include <newui/utils.h>

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <system_error>
#include <type_traits>
#include <utility>

namespace codetools
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr const char* kUserPresets = "CMakeUserPresets.json";
        constexpr const char* kSuffix = "-profile";

        struct LibraryFree
        {
            void operator()(HMODULE module) const { ::FreeLibrary(module); }
        };
        using MappedImage = std::unique_ptr<std::remove_pointer_t<HMODULE>, LibraryFree>;

        bool has(const std::string& text, const char* part)
        {
            return newui::toLowerCase(text).find(part) != std::string::npos;
        }

        std::string variable(const build::ConfigurePreset& preset, const std::string& name)
        {
            const auto found = preset.cacheVariables.find(name);
            return found != preset.cacheVariables.end() ? found->second : std::string();
        }

        bool compilesSymbols(const std::string& flags)
        {
            return has(flags, "/z7") || has(flags, "/zi") || has(flags, "-z7") || has(flags, "-zi");
        }

        bool linksSymbols(const std::string& flags)
        {
            return has(flags, "/debug") || has(flags, "-debug");
        }

        const build::ConfigurePreset* configureOf(const build::Presets& presets, const std::string& choice)
        {
            const std::optional<build::BuildChoice> found = presets.choice(choice);
            return found ? presets.findConfigure(found->configurePreset) : nullptr;
        }

        bool fitsProfiling(const build::Presets& presets, const std::string& choice)
        {
            const std::string configuration = newui::toLowerCase(build::configurationOf(presets, choice));
            const build::ConfigurePreset* preset = configureOf(presets, choice);
            return preset != nullptr &&
                   (configuration == "relwithdebinfo" ||
                    (configuration == "release" &&
                     compilesSymbols(variable(*preset, "CMAKE_CXX_FLAGS_RELEASE") + " " + variable(*preset, "CMAKE_CXX_FLAGS")) &&
                     linksSymbols(variable(*preset, "CMAKE_EXE_LINKER_FLAGS_RELEASE") + " " + variable(*preset, "CMAKE_EXE_LINKER_FLAGS"))));
        }

        // gcc, g++, clang, clang++: not cl's flags. clang-cl takes them.
        bool gnuCompiler(const build::ConfigurePreset& preset)
        {
            const std::string name = newui::toLowerCase(
                fs::u8path(variable(preset, "CMAKE_CXX_COMPILER") + variable(preset, "CMAKE_C_COMPILER")).filename().u8string());
            return name.find("clang-cl") == std::string::npos && (name.find("clang") != std::string::npos || name.find("gcc") != std::string::npos ||
                                                                 name.find("g++") != std::string::npos);
        }

        std::string jsonText(const std::string& text)
        {
            return newui::wideToUtf8(lex::json5::quote(newui::utf8ToWide(text)));
        }

        // cmake reads strict JSON: keys in quotes, and no comma before a ] or }. lex's editing leaves both in what it adds.
        std::wstring strictJson(const std::wstring& text)
        {
            const auto isWord = [](wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'$'; };
            const auto nextAfter = [&text](std::size_t at) {
                const std::size_t next = text.find_first_not_of(L" \t\r\n", at);
                return next == std::wstring::npos ? L'\0' : text[next];
            };
            std::wstring out;
            std::size_t i = 0;
            while (i < text.size())
            {
                std::size_t end = i + 1;
                if (text[i] == L'"')
                {
                    while (end < text.size() && text[end] != L'"')
                    {
                        end += text[end] == L'\\' ? 2 : 1;
                    }
                    ++end;
                    out += text.substr(i, end - i);
                }
                else if (isWord(text[i]))
                {
                    while (end < text.size() && isWord(text[end]))
                    {
                        ++end;
                    }
                    const std::wstring word = text.substr(i, end - i);
                    out += nextAfter(end) == L':' ? L"\"" + word + L"\"" : word;
                }
                else if (text[i] != L',' || (nextAfter(end) != L']' && nextAfter(end) != L'}'))
                {
                    out += text[i];
                }
                i = end;
            }
            return out;
        }

        // `source` with `value` at the end of the array `key`, which is made when it isn't there.
        std::optional<std::wstring> withElement(const std::wstring& source, const std::wstring& key, const std::wstring& value, const std::wstring& newLine)
        {
            std::optional<std::wstring> text = lex::json5::removeValue(source, { key });
            if (text)
            {
                text = *text == source ? lex::json5::setValue(source, { key }, L"[" + newLine + L"  ]") : source;
            }
            return text ? lex::json5::appendValue(*text, { key }, value) : std::nullopt;
        }

        // Beside the inherited one; inside it when that is a folder at the project's top, where git may not ignore another.
        std::string buildFolder(const build::Presets& presets, const build::ConfigurePreset& base, const std::string& name)
        {
            const fs::path source = presets.sourceDir.lexically_normal();
            const fs::path inherited = base.binaryDir.empty() ? source / "out" / "build" / fs::u8path(base.name) : base.binaryDir;
            const bool top = inherited.parent_path() == source || inherited == source;
            const fs::path folder = (top ? inherited : inherited.parent_path()) / fs::u8path(name);
            const fs::path relative = folder.lexically_relative(source);
            const bool inside = !relative.empty() && *relative.begin() != "..";
            std::string path = inside ? "${sourceDir}/" : "";
            for (const char c : (inside ? relative : folder).generic_u8string())
            {
                path += c == '$' ? std::string("${dollar}") : std::string(1, c);
            }
            return path;
        }

        std::string joined(const std::string& flags, const std::string& more)
        {
            return flags.empty() ? more : flags + " " + more;
        }

        // Release as the inherited preset has it, with symbols. ninja-profile in this repository's CMakePresets.json is the pattern.
        std::vector<std::pair<std::string, std::string>> variables(const build::ConfigurePreset& base, bool gnu, bool multi)
        {
            std::vector<std::pair<std::string, std::string>> all;
            if (!multi)
            {
                all.emplace_back("CMAKE_BUILD_TYPE", gnu ? "RelWithDebInfo" : "Release");
            }
            if (gnu)
            {
                return all;
            }
            for (const char* name : { "CMAKE_CXX_FLAGS_RELEASE", "CMAKE_C_FLAGS_RELEASE" })
            {
                const std::string set = variable(base, name);
                const std::string flags = set.empty() ? "/O2 /Ob2 /DNDEBUG" : set;
                all.emplace_back(name, compilesSymbols(flags) ? flags : joined(flags, "/Zi"));
            }
            for (const char* name : { "CMAKE_EXE_LINKER_FLAGS_RELEASE", "CMAKE_SHARED_LINKER_FLAGS_RELEASE", "CMAKE_MODULE_LINKER_FLAGS_RELEASE" })
            {
                const std::string flags = variable(base, name);
                all.emplace_back(name, linksSymbols(flags) ? flags : joined(flags, "/INCREMENTAL:NO /DEBUG /OPT:REF /OPT:ICF"));
            }
            return all;
        }
    }

    bool optimizedConfiguration(const std::string& configuration)
    {
        return !configuration.empty() && newui::toLowerCase(configuration) != "debug";
    }

    bool optimizedFlags(const std::vector<std::string>& flags)
    {
        const auto last = std::find_if(flags.rbegin(), flags.rend(), [](const std::string& flag) { return flag.rfind("-O", 0) == 0; });
        return last == flags.rend() || *last != "-O0";
    }

    bool hasPdb(const fs::path& program)
    {
        std::error_code ec;
        fs::path beside = program;
        if (fs::exists(beside.replace_extension(".pdb"), ec))
        {
            return true;
        }
        const MappedImage image(::LoadLibraryExW(program.c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE));
        if (!image)
        {
            return false;
        }
        const char* base = reinterpret_cast<const char*>(reinterpret_cast<std::uintptr_t>(image.get()) & ~std::uintptr_t(0xFFFF));   // the low bits are flags
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const std::uint64_t size = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew)->OptionalHeader.SizeOfImage;   // Windows has checked them
        const std::string recorded = dbg::recordedPdbPath([base, size](std::uint64_t rva, void* out, std::uint32_t count) {
            if (rva > size || count > size - rva)
            {
                return false;
            }
            std::memcpy(out, base + rva, count);
            return true;
        });
        const fs::path pdb = fs::u8path(recorded);
        const bool local = recorded.size() > 2 && recorded[1] == ':';
        return !recorded.empty() && ((local && fs::exists(pdb, ec)) || fs::exists(program.parent_path() / pdb.filename(), ec));
    }

    std::string profileNote(bool optimized, bool symbols)
    {
        std::string note;
        if (!optimized)
        {
            note = "this build isn't optimized: an optimized one spends its time in other places";
        }
        if (!symbols)
        {
            note += std::string(note.empty() ? "" : "; ") + "the program has no PDB, so its functions have no names";
        }
        return note;
    }

    std::optional<ProfilingPreset> findProfilingPreset(const build::Presets& presets, const std::string& choice)
    {
        const build::ConfigurePreset* base = configureOf(presets, choice);
        if (base == nullptr)
        {
            return std::nullopt;
        }
        std::optional<ProfilingPreset> found;
        for (const build::BuildChoice& other : presets.choices())
        {
            const build::ConfigurePreset* preset = presets.findConfigure(other.configurePreset);
            if (other.id == choice || preset->generator != base->generator || !fitsProfiling(presets, other.id))
            {
                continue;
            }
            const bool made = other.id.rfind(base->name + kSuffix, 0) == 0;
            if (made || !found)
            {
                found = ProfilingPreset{ other.id, other.displayName };
            }
            if (made)
            {
                break;
            }
        }
        return found;
    }

    bool canAddProfilingPreset(const build::Presets& presets, const std::string& choice)
    {
        const build::ConfigurePreset* base = configureOf(presets, choice);
        return base != nullptr && !base->builtIn;
    }

    std::optional<ProfilingPreset> addProfilingPreset(const build::Presets& presets, const std::string& choice, std::string& error)
    {
        const std::optional<build::BuildChoice> from = presets.choice(choice);
        const build::ConfigurePreset* base = configureOf(presets, choice);
        if (!from || base == nullptr || base->builtIn)
        {
            error = "there is no preset " + choice + " to start from";
            return std::nullopt;
        }
        ProfilingPreset made;
        made.id = base->name + kSuffix;
        for (std::size_t i = 2; presets.findConfigure(made.id) != nullptr || presets.findBuild(made.id) != nullptr; ++i)
        {
            made.id = base->name + kSuffix + std::to_string(i);
        }
        made.displayName = from->displayName + " (profile)";

        const bool gnu = gnuCompiler(*base);
        const bool multi = !base->generator.empty() && (has(base->generator, "visual studio") || has(base->generator, "multi-config"));
        std::string cache;
        for (const auto& [name, value] : variables(*base, gnu, multi))
        {
            cache += (cache.empty() ? "\n        " : ",\n        ") + jsonText(name) + ": " + jsonText(value);
        }
        const std::string names = "\"name\": " + jsonText(made.id) + ",\n      \"displayName\": " + jsonText(made.displayName);
        const std::string configure = "{\n      " + names + ",\n      \"inherits\": " + jsonText(base->name) + ",\n      \"binaryDir\": " +
                                      jsonText(buildFolder(presets, *base, made.id)) + ",\n      \"cacheVariables\": {" + cache + "\n      }\n    }";
        const std::string inherits = from->buildPreset.empty() ? std::string() : ",\n      \"inherits\": " + jsonText(from->buildPreset);
        const std::string buildEntry = "{\n      " + names + inherits + ",\n      \"configurePreset\": " + jsonText(made.id) + ",\n      \"configuration\": \"" +
                                  (gnu ? "RelWithDebInfo" : "Release") + "\"\n    }";

        const fs::path file = presets.sourceDir / kUserPresets;
        std::error_code ec;
        const bool existed = fs::exists(file, ec);
        std::string before;
        if (existed && !statefile::read(file, before))
        {
            error = std::string("can't read ") + kUserPresets;
            return std::nullopt;
        }
        const std::string start = existed ? before : "{\n  \"version\": 3,\n  \"configurePresets\": [\n  ],\n  \"buildPresets\": [\n  ]\n}\n";
        const bool crlf = start.find("\r\n") != std::string::npos;
        const auto wide = [crlf](const std::string& text) {
            std::string lines;
            for (const char c : text)
            {
                lines += c == '\n' && crlf ? std::string("\r\n") : std::string(1, c);
            }
            return newui::utf8ToWide(lines);
        };
        std::optional<std::wstring> text;
        if (newui::wideToUtf8(newui::utf8ToWide(start)) == start)   // else it isn't UTF-8 and would change
        {
            text = withElement(newui::utf8ToWide(start), L"configurePresets", wide(configure), wide("\n"));
        }
        if (text)
        {
            text = withElement(*text, L"buildPresets", wide(buildEntry), wide("\n"));
        }
        if (!text)
        {
            error = std::string(kUserPresets) + " has errors: put them right first";
            return std::nullopt;
        }
        if (!statefile::write(file, newui::wideToUtf8(strictJson(*text))))
        {
            error = std::string("can't write ") + kUserPresets;
            return std::nullopt;
        }
        const build::Presets now = build::loadPresets(presets.sourceDir);
        const build::ConfigurePreset* added = configureOf(now, made.id);
        const bool ownFolder = added != nullptr && std::none_of(now.configure.begin(), now.configure.end(), [added](const build::ConfigurePreset& other) {
            return &other != added && !other.hidden && other.binaryDir == added->binaryDir;
        });
        if (!ownFolder || !fitsProfiling(now, made.id))
        {
            existed ? statefile::write(file, before) : fs::remove(file, ec);
            error = "the new preset doesn't work with this project's presets, so " + std::string(kUserPresets) + " is as it was";
            return std::nullopt;
        }
        return made;
    }
}
