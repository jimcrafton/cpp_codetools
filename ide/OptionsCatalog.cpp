#include "OptionsCatalog.h"

#include "StateFile.h"

#include <cpptools_codegen/formatting.h>

#include <lex/json5_edit.h>
#include <newui/utils.h>

#include <algorithm>
#include <cwctype>
#include <sstream>

namespace codetools
{
    namespace
    {
        using Kind = OptionDef::Kind;
        using S = CodeToolsVsix::Settings;

        constexpr S::Def kNoKey{ "", "" };

        OptionDef boolOption(const S::Def& setting, const char* group, const char* title, const char* description)
        {
            OptionDef option;
            option.setting = setting;
            option.group = group;
            option.title = title;
            option.description = description;
            option.kind = Kind::Bool;
            return option;
        }

        OptionDef intOption(const S::Def& setting, const char* group, const char* title, const char* description, int minValue,
                            int maxValue, const char* unit)
        {
            OptionDef option = boolOption(setting, group, title, description);
            option.kind = Kind::Int;
            option.minValue = minValue;
            option.maxValue = maxValue;
            option.unit = unit;
            return option;
        }

        OptionDef choiceOption(const S::Def& setting, const char* group, const char* title, const char* description,
                               std::vector<std::string> choices)
        {
            OptionDef option = boolOption(setting, group, title, description);
            option.kind = Kind::Choice;
            option.choices = std::move(choices);
            return option;
        }

        OptionDef textOption(const S::Def& setting, const char* group, const char* title, const char* description)
        {
            OptionDef option = boolOption(setting, group, title, description);
            option.kind = Kind::Text;
            return option;
        }

        OptionDef noteOption(const char* group, const char* title, const char* description, const char* note)
        {
            OptionDef option = boolOption(kNoKey, group, title, description);
            option.kind = Kind::Note;
            option.note = note;
            return option;
        }

        std::string lower(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }

        bool isDefault(const OptionDef& option, const std::wstring& value)
        {
            if (option.kind == Kind::Bool)
            {
                const bool wanted = value == L"true";
                return wanted == (std::string(option.setting.defaultValue) == "true");
            }
            return value == newui::utf8ToWide(option.setting.defaultValue);
        }
    }

    std::size_t OptionGroup::depth() const
    {
        return static_cast<std::size_t>(std::count(path.begin(), path.end(), '/'));
    }

    const std::vector<OptionGroup>& OptionsCatalog::groups()
    {
        static const std::vector<OptionGroup> kGroups = {
            { "Text Editor", "Text Editor", "How the code editors behave." },
            { "Text Editor/C++", "C++", "The C++ editor. Changes apply to open editors." },
            { "Text Editor/Git", "Git", "What the editor shows from the repository a file is in." },
            { "Text Editor/Formatting", "Formatting", "Format Document and Format Selection: clang-format, for C, C++, JSON and the other languages it knows." },
            { "Text Editor/bob", "bob", "The bob editor. bob's own front end checks and completes as you type." },
            { "Text Editor/Large Files", "Large Files",
              "What is turned off in large files, so they open and type fast. A line above the text says so and can turn it back on." },
            { kFontsAndColors, "Fonts and Colors",
              "Each language's font and colors, light and dark. A language takes what it doesn't set from All languages." },
            { "Designer", "Designer", "The .newui designer. Pane widths apply to designers opened afterward." },
            { "Project Explorer", "Project Explorer", "The explorer pane." },
            { "Build", "Build", "Building and running the open folder." },
            { "Build/Tools and Directories", "Tools and Directories",
              "Folders for every project you open, separated by ; in a list. A change applies from the next build." },
            { "Debugger", "Debugger", "Debugging C++ and bob programs." },
            { "Performance", "Performance", "CPU and memory of the program you run, and Debug > Profile." },
            { "Terminal", "Terminal", "The Terminal panel." },
            { "Remote Hosts", "Remote Hosts", "The Linux and Mac computers you connect to. Opening a project never connects." },
            { "Claude", "Claude", "The Claude panel and what MCP clients may do in this window." },
            { "Claude/Panel", "Panel", "The Claude panel. It never starts a paid call by itself." },
            { kCommands, "Commands",
              "Commands Claude and other MCP clients may run in the open folder without asking. Remove works at once." },
            { "Claude/MCP Server", "MCP Server", "What MCP clients such as Claude Code may do in this window." },
        };
        return kGroups;
    }

    const std::vector<OptionDef>& OptionsCatalog::options()
    {
        static const std::vector<OptionDef> kOptions = {
            boolOption(S::kWordWrap, "Text Editor/C++", "Word wrap", "Wrap long lines instead of scrolling sideways."),
            boolOption(S::kSemanticHighlighting, "Text Editor/C++", "Color names by meaning",
                       "Give the names in C++ and bob files the colors set under \"Names\" in Fonts and Colors: a field, a parameter, a macro. "
                       "Needs the file's analysis."),
            boolOption(S::kGitBlame, "Text Editor/Git", "Who changed the line",
                       "Show who last changed the caret's line, when, and the commit's summary at the end of the line."),
            choiceOption(S::kDiffLayout, "Text Editor/Git", "Diffs open", "As one text or as two. The switch in a diff changes this too.", { "unified", "side by side" }),
            choiceOption(S::kMergeLayout, "Text Editor/Git", "Result of a merge", "Where the merge editor shows it. The switch there changes this too.",
                         { "below", "in the middle" }),
            choiceOption(S::kHistoryShows, "Text Editor/Git", "History shows", "Commits in a row as one line, or each. The switch in the History tab changes this too.",
                         { "branches and merges", "every commit" }),
            boolOption(S::kInactiveNotes, "Text Editor/C++", "Notes on inactive code",
                       "Show a short note, such as \"inactive: depends on FEATURE_X\", after the first line the preprocessor skips."),
            boolOption(S::kFadeInactive, "Text Editor/C++", "Fade inactive code", "Keep syntax colors in skipped code, faded toward the background."),
            intOption(S::kFadeStrength, "Text Editor/C++", "Inactive code fade", "How far faded colors move toward the background.", 0, 100, "%"),
            intOption(S::kHighlightDelayMs, "Text Editor/C++", "Highlight delay",
                      "How long typing must pause before colors and folds are recomputed.", 0, 5000, "ms"),
            intOption(S::kDiagnosticsDelayMs, "Text Editor/C++", "Diagnostics delay",
                      "How long typing must pause before new errors show, in C++ and bob. On the line being typed they wait longer: until the "
                      "caret leaves it, the file is saved, or typing pauses for two seconds.", 0, 10000, "ms"),
            intOption(S::kCompletionUnits, "Text Editor/C++", "Files kept ready for completion",
                      "How many C++ files, the last ones completed in, keep a parse of their own for fast completion. Each takes "
                      "memory, more for a file with large headers.", 1, 8, "files"),
            intOption(S::kPeekTabWidth, "Text Editor/C++", "Tab width in problem previews",
                      "A tab in a source excerpt is shown as this many columns.", 1, 16, "columns"),
            intOption(S::kMinimapWidth, "Text Editor/C++", "Minimap width",
                      "The strip beside the scrollbar that shows matches and problems.", 12, 200, "DIP"),
            choiceOption(S::kFormatFallbackStyle, "Text Editor/Formatting", "Style without a .clang-format",
                         "A .clang-format above the file is always used. For a file without one: this style, or none, which leaves it as it is.",
                         cpptools_codegen::fallbackStyles()),
            boolOption(S::kFormatOnSave, "Text Editor/Formatting", "Format on save", "Format a file each time it is saved, as an undo step of its own."),
            intOption(S::kLargeFileAnalysisMb, "Text Editor/Large Files", "Analysis up to",
                      "Larger C++ and bob files open without errors, completion and Go to Definition, and a C++ one's symbols aren't read "
                      "(from the next time the folder is opened). 0: no limit.", 0, S::kMaxLargeFileMb, "MB"),
            intOption(S::kLargeFileColorsMb, "Text Editor/Large Files", "Colors and folding up to",
                      "Larger files of any language open without those too. 0: no limit.", 0, S::kMaxLargeFileMb, "MB"),
            intOption(S::kSearchMaxFileMb, "Text Editor/Large Files", "Find in Files up to",
                      "Larger files are skipped by Find in Files, which says how many. 0: no limit.", 0, S::kMaxLargeFileMb, "MB"),
            choiceOption(S::kBobAnalysis, "Text Editor/bob", "bob analysis",
                         "Where bob's front end runs. In a separate process (bobc --serve) a crash can't harm codetools; it needs a "
                         "built bobc, which can't be rebuilt while it runs.",
                         { "in process", "separate process" }),
            intOption(S::kBobTimeLimit, "Text Editor/bob", "Analysis time limit",
                      "A file bob hasn't answered for in this time isn't analyzed again until its text changes.", 1, 3600, "s"),
            intOption(S::kToolboxWidth, "Designer", "Toolbox width", "Width of the toolbox pane.", 120, 800, "DIP"),
            intOption(S::kPropertiesWidth, "Designer", "Properties width", "Width of the properties pane.", 160, 900, "DIP"),
            intOption(S::kCanvasWidth, "Designer", "Blank canvas width", "Width of the design surface for a new, empty document.", 100, 4000, "DIP"),
            intOption(S::kNewControlWidth, "Designer", "New control width", "Width of a control dropped from the toolbox.", 20, 1000, "DIP"),
            intOption(S::kHandleSize, "Designer", "Selection handle size", "Side of the square resize handles on the selected control.", 3, 24, "DIP"),
            choiceOption(S::kExplorerDefaultView, "Project Explorer", "Default view", "The view shown when a folder opens.",
                         { "Files", "Symbols", "Products", "Analysis" }),
            textOption(S::kToolFolders, "Build/Tools and Directories", "Tool folders",
                       "Where CMake builds look first for cmake, ninja, python and other programs. A configured build folder keeps "
                       "the tools it found."),
            textOption(S::kIncludeFolders, "Build/Tools and Directories", "Include folders",
                       "Searched after the project's and the compiler's own. Not used by Visual Studio generator presets. Rebuild "
                       "after a change."),
            textOption(S::kLibraryFolders, "Build/Tools and Directories", "Library folders",
                       "Searched after the compiler's own. Not used by Visual Studio generator presets. Rebuild after a change."),
            noteOption("Build/Tools and Directories", "Sharing a project",
                       "A project that needs these include or library folders won't build on another computer. A named folder is "
                       "written into the project's own CMakeUserPresets.json instead.", "Prefer named folders"),
            textOption(S::kNamedFolders, "Build/Tools and Directories", "Named folders",
                       "name=folder, such as newui=D:\\code\\newui. New Project offers them for the libraries it can use."),
            textOption(S::kWinstaller, "Build/Tools and Directories", "winstaller.exe",
                       "The program that makes the MSI for Build Installer. Empty: beside codetools.exe, then the tool folders and PATH."),
            textOption(S::kBobRoot, "Build/Tools and Directories", "bob root",
                       "A bob checkout; its out/build/x64-release/bin/bobc.exe builds bob projects whose bob.json5 names no bobc. "
                       "Empty: BOB_ROOT, then PATH."),
            textOption(S::kBobQemu, "Build/Tools and Directories", "QEMU",
                       "qemu-system-x86_64.exe, for running uefi targets. Empty: PATH, then C:\\Program Files\\qemu."),
            textOption(S::kBobOvmf, "Build/Tools and Directories", "OVMF firmware",
                       "The UEFI firmware QEMU boots (edk2-x86_64-code.fd). Empty: share\\edk2-x86_64-code.fd beside QEMU."),
            boolOption(S::kBreakOnBobTraps, "Debugger", "Break on bob traps",
                       "Stop at the line of a bob program that traps, such as an index out of range, before the program ends."),
            boolOption(S::kBreakOnBobContracts, "Debugger", "Break on contract failures",
                       "Stop at a pre, post or check that: of a bob program that fails."),
            boolOption(S::kShowExternalCode, "Debugger", "Show external code",
                       "List every frame in the call stack. Off: frames without source and bob's runtime are one row, which a click opens."),
            boolOption(S::kPerformanceOpens, "Performance", "Show when a program starts",
                       "Bring the Performance panel to the front at F5 and Ctrl+F5. It records either way."),
            boolOption(S::kPerformanceCounts, "Performance", "Count threads and handles",
                       "Also threads, handles, GDI and USER objects. Applies from the next start."),
            textOption(S::kPerformanceMarks, "Performance", "Mark output lines",
                       "A regular expression, such as error|loaded. Lines of the program's output that match get a mark on the time axis, which a click "
                       "opens. Applies from the next start."),
            intOption(S::kPerformanceReadings, "Performance", "Readings per second",
                      "How often a program you start is measured. Applies from the next start.", 1, 10, ""),
            intOption(S::kLongestProfile, "Performance", "Longest profile",
                      "Debug > Profile stops recording after this. The program goes on running.", 1, 60, "minutes"),
            choiceOption(S::kProfileRate, "Performance", "Profile samples per second",
                         "How often Debug > Profile looks at a busy thread. More is more exact in a short recording, and slows the program down more.",
                         { "250", "500", "1000" }),
            boolOption(S::kProfileHeat, "Performance", "Heat in editors",
                       "While a profile is open, show in the margin what lines and loops cost. The same as Debug > Heat in Editors."),
            textOption(S::kTerminalProfiles, "Terminal", "Profiles",
                       "The shells a new tab offers, separated by ; and the default first: PowerShell, Command Prompt, Developer PowerShell, "
                       "or your own as Name = command line."),
            textOption(S::kRemoteHosts, "Remote Hosts", "Hosts",
                       "The Linux and Mac computers you connect to, separated by ;. Such as Dev box = ssh me@devbox; Ubuntu = wsl Ubuntu. "
                       "ssh uses your own ssh config and keys."),
            textOption(S::kRemoteCopies, "Remote Hosts", "Copies of host folders",
                       "Where File > Open Folder on Host keeps its copies on this computer. Empty: %LOCALAPPDATA%\\codetools\\hosts. "
                       "Applies to folders you open from now on."),
            textOption(S::kRemoteToolFolders, "Remote Hosts", "Tool folders on hosts",
                       "Where a host has CMake, Ninja, git, compilers and debuggers, when codetools doesn't find them or finds the wrong ones: "
                       "Mac = /opt/homebrew/bin:/usr/local/bin; Dev box = /opt/cmake-4/bin. They are looked in first, then the PATH of your login shell "
                       "there. Applies from the next connection."),
            textOption(S::kRemoteDebuggers, "Remote Hosts", "Debuggers",
                       "The debugger on a host, when you want another than the one codetools picks: Dev box = gdb; Ubuntu = /opt/llvm/bin/lldb-dap. "
                       "Otherwise lldb-dap 20 or later, else gdb 14 or later."),
            boolOption(S::kRemoteInTerminal, "Remote Hosts", "Run programs in the Terminal panel",
                       "You can type to them there. Off: their output goes to Output or the Debug console, and they get no input. "
                       "Applies from the next start."),
            boolOption(S::kRemoteCoreDumps, "Remote Hosts", "Keep core dumps",
                       "A program run on a host without the debugger may leave a core dump when it crashes, for Debug > Open Core Dump on Host. "
                       "They can be large, and stay on the host until you delete them."),
            intOption(S::kClaudeMaxTurns, "Claude/Panel", "Steps per prompt",
                      "Model calls per prompt before the panel stops and offers Continue.", 1, 500, "steps"),
            textOption(S::kClaudeModels, "Claude/Panel", "Models",
                       "The panel's model picker, comma-separated (names or aliases such as opus). Default is always offered."),
            noteOption("Claude/Panel", "Always allow", "Kept per folder in your profile, never in this file or in a folder's .codetools.",
                       "Set from the panel's cards"),
            noteOption(kCommands, "Always allowed commands",
                       "Added with Always allow on the question. One for a build or a test program runs whatever the next build makes.", ""),
            choiceOption(S::kMcpPolicy, "Claude/MCP Server", "Policy",
                         "read-only: look only. standard: edit, build, debug and run safe commands. full: every tool and command.",
                         { "read-only", "standard", "full" }),
        };
        return kOptions;
    }

    const OptionGroup* OptionsCatalog::group(const std::string& path)
    {
        for (const OptionGroup& g : groups())
        {
            if (g.path == path)
            {
                return &g;
            }
        }
        return nullptr;
    }

    std::vector<const OptionDef*> OptionsCatalog::inGroup(const std::string& path)
    {
        std::vector<const OptionDef*> found;
        for (const OptionDef& option : options())
        {
            if (option.group == path || option.group.rfind(path + "/", 0) == 0)
            {
                found.push_back(&option);
            }
        }
        return found;
    }

    std::vector<const OptionDef*> OptionsCatalog::search(const std::string& query)
    {
        std::vector<std::string> words;
        std::istringstream in(lower(query));
        std::string word;
        while (in >> word)
        {
            words.push_back(word);
        }
        std::vector<const OptionDef*> found;
        if (words.empty())
        {
            return found;
        }
        for (const OptionDef& option : options())
        {
            const OptionGroup* g = group(option.group);
            const std::string text = lower(option.title + " " + option.description + " " + (g != nullptr ? g->path : std::string()));
            const bool all = std::all_of(words.begin(), words.end(), [&](const std::string& w) { return text.find(w) != std::string::npos; });
            if (all)
            {
                found.push_back(&option);
            }
        }
        return found;
    }

    std::vector<std::wstring> OptionsCatalog::keyPath(const std::string& key)
    {
        std::string rest = key;
        const std::string prefix = "CodeTools.";
        if (rest.rfind(prefix, 0) == 0)
        {
            rest = rest.substr(prefix.size());
        }
        std::vector<std::wstring> path;
        std::size_t start = 0;
        while (start <= rest.size())
        {
            const std::size_t dot = rest.find('.', start);
            const std::size_t end = dot == std::string::npos ? rest.size() : dot;
            path.push_back(newui::utf8ToWide(rest.substr(start, end - start)));
            if (dot == std::string::npos)
            {
                break;
            }
            start = dot + 1;
        }
        return path;
    }

    std::wstring OptionsCatalog::rawValue(const OptionDef& option, const std::wstring& value)
    {
        switch (option.kind)
        {
        case Kind::Bool:
            return value == L"true" ? L"true" : L"false";
        case Kind::Int:
            return value;
        default:
            return lex::json5::quote(value);
        }
    }

    std::string OptionsCatalog::check(const OptionDef& option, const std::wstring& value)
    {
        switch (option.kind)
        {
        case Kind::Bool:
            return value == L"true" || value == L"false" ? std::string() : "must be on or off";
        case Kind::Int:
        {
            const std::string range = " from " + std::to_string(option.minValue) + " to " + std::to_string(option.maxValue);
            if (value.empty() || value.size() > 9 || !std::all_of(value.begin(), value.end(), [](wchar_t c) { return std::iswdigit(c) != 0; }))
            {
                return "must be a whole number" + range;
            }
            const int n = std::stoi(value);
            return n < option.minValue || n > option.maxValue ? "must be" + range : std::string();
        }
        case Kind::Choice:
        {
            const std::string text = newui::wideToUtf8(value);
            return std::find(option.choices.begin(), option.choices.end(), text) != option.choices.end() ? std::string() : "is not one of the choices";
        }
        case Kind::Text:
            if (value.size() > kMaxTextChars)
            {
                return "must be at most " + std::to_string(kMaxTextChars) + " characters";
            }
            return value.find_first_of(L"\r\n") != std::wstring::npos ? "must be one line" : std::string();
        default:
            return "cannot be changed here";
        }
    }

    std::optional<std::wstring> OptionsCatalog::applyChanges(std::wstring_view source, const std::vector<OptionChange>& changes)
    {
        std::wstring text(source);
        for (const OptionChange& change : changes)
        {
            const OptionDef& option = *change.first;
            if (option.kind == Kind::Note)
            {
                continue;
            }
            const std::vector<std::wstring> path = keyPath(option.setting.key);
            const std::optional<std::wstring> next = isDefault(option, change.second)
                                                         ? lex::json5::removeValue(text, path)
                                                         : lex::json5::setValue(text, path, rawValue(option, change.second));
            if (!next)
            {
                return std::nullopt;
            }
            text = *next;
        }
        return text;
    }

    std::optional<std::wstring> OptionsCatalog::applyKeyChanges(std::wstring_view source, const std::vector<KeyChange>& changes)
    {
        std::wstring text(source);
        for (const KeyChange& change : changes)
        {
            const std::vector<std::wstring> path = keyPath(change.first);
            const std::optional<std::wstring> next = change.second ? lex::json5::setValue(text, path, *change.second)
                                                                   : lex::json5::removeValue(text, path);
            if (!next)
            {
                return std::nullopt;
            }
            text = *next;
        }
        return text;
    }

    std::string OptionsCatalog::writeChanges(const std::filesystem::path& path, const std::vector<OptionChange>& changes)
    {
        return writeChanges(path, changes, std::vector<KeyChange>());
    }

    std::string OptionsCatalog::writeChanges(const std::filesystem::path& path, const std::vector<OptionChange>& changes,
                                             const std::vector<KeyChange>& keyChanges)
    {
        if (path.empty())
        {
            return "there is no settings file (no %APPDATA% folder)";
        }
        for (const OptionChange& change : changes)
        {
            const std::string problem = check(*change.first, change.second);
            if (!problem.empty())
            {
                return change.first->title + " " + problem;
            }
        }
        std::string text;
        std::error_code ec;
        if (!statefile::read(path, text) && std::filesystem::exists(path, ec))
        {
            return "cannot read " + path.u8string();
        }
        std::optional<std::wstring> next = applyChanges(newui::utf8ToWide(text), changes);
        if (next)
        {
            next = applyKeyChanges(*next, keyChanges);
        }
        if (!next)
        {
            return path.filename().u8string() + " has errors; open it and fix them first";
        }
        if (!statefile::write(path, newui::wideToUtf8(*next)))
        {
            return "cannot write " + path.u8string();
        }
        return std::string();
    }
}
