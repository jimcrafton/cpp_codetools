#include "Workspace.h"

#include "StateFile.h"

#include <json5/json5_input.hpp>
#include <json5/json5_output.hpp>
#include <json5/json5_reflect.hpp>

#include <newui/utils.h>
#include <paths/paths.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace codetools
{
    // The fields the session file had before version 1, all of them its folder's.
    struct OldSession
    {
        newui::DockState docks = SharedState().docks;
        std::string debugExe;
        std::string debugArgs;
        std::string debugCwd;
        std::string debugSymbols;
        std::string buildPreset;
        std::string buildTarget;
        std::vector<std::string> mcpApprovedFiles;
        std::vector<std::string> mcpApprovedDumps;
        std::vector<std::string> mcpApprovedReads;
    };
}

JSON5_CLASS(newui::DockState::Area, size, collapsed)
JSON5_CLASS(newui::DockState::PanelState, id, collapsed, userHidden, floating, floatX, floatY, bodyHeight, side)
JSON5_CLASS(newui::DockState, areas, panels, selected)
JSON5_CLASS(codetools::OpenTab, path, position, line, column, firstLine, active)
JSON5_CLASS(codetools::LaunchSettings, target, args, cwd, env, hostFiles)
JSON5_CLASS(codetools::SharedState, docks, tabs, buildPreset, buildTarget, launch)
JSON5_CLASS(codetools::DiagramViewState, path, zoom, scrollX, scrollY)
JSON5_CLASS(codetools::AllowedCommand, profile, command)
JSON5_CLASS(codetools::HostFolderState, host, path, large)
JSON5_CLASS(codetools::PrivateState, folder, mcpApprovedFiles, mcpApprovedDumps, mcpApprovedReads, claudeAlwaysAllow, claudeAlwaysAllowCommands, outsideTabs, debugExe,
            debugArgs, debugCwd, debugSymbols, diagramViews, gitTrusted, hosts, hostWork, hostFolder)
JSON5_CLASS(codetools::OldSession, docks, debugExe, debugArgs, debugCwd, debugSymbols, buildPreset, buildTarget, mcpApprovedFiles,
            mcpApprovedDumps, mcpApprovedReads)

namespace codetools
{
    namespace
    {
        std::string hashOf(const std::string& text)
        {
            std::uint64_t hash = 14695981039346656037ull;   // FNV-1a
            for (const unsigned char c : text)
            {
                hash = (hash ^ c) * 1099511628211ull;
            }
            char buffer[17];
            std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
            return buffer;
        }

        // Names of keys that would grant something, anywhere in the document.
        void findPermissionKeys(const json5::value& value, std::vector<std::string>& found)
        {
            if (value.is_object())
            {
                for (const auto& [key, child] : json5::object_view(value))
                {
                    const std::string name = newui::toLowerCase(std::string(key));
                    if (name.find("approv") != std::string::npos || name.find("allow") != std::string::npos ||
                        name.find("policy") != std::string::npos || name.find("permission") != std::string::npos)
                    {
                        found.push_back(std::string(key));
                    }
                    findPermissionKeys(child, found);
                }
            }
            else if (value.is_array())
            {
                for (const json5::value& child : json5::array_view(value))
                {
                    findPermissionKeys(child, found);
                }
            }
        }

        bool nonEmpty(const OldSession& old)
        {
            return !old.debugExe.empty() || !old.debugArgs.empty() || !old.debugCwd.empty() || !old.debugSymbols.empty() ||
                   !old.mcpApprovedFiles.empty() || !old.mcpApprovedDumps.empty() || !old.mcpApprovedReads.empty();
        }
    }

    SharedState::SharedState()
    {
        docks.areas[int(newui::DockSide::Left)].size = kLeftAreaSize;
        docks.areas[int(newui::DockSide::Bottom)].size = kBottomAreaSize;
    }

    Workspace::Workspace(std::filesystem::path folder, std::filesystem::path privateRoot)
        : folder_(std::move(folder)), privateRoot_(std::move(privateRoot))
    {
    }

    std::string Workspace::identity(const std::filesystem::path& folder)
    {
        std::string text = newui::toLowerCase(newui::wideToUtf8(paths::CheckedPath::check(folder.wstring()).target()));
        std::replace(text.begin(), text.end(), '/', '\\');
        while (!text.empty() && text.back() == '\\')
        {
            text.pop_back();
        }
        return text;
    }

    std::string Workspace::key(const std::filesystem::path& folder)
    {
        const std::string whole = identity(folder);
        if (whole.empty())
        {
            return std::string();
        }
        std::string name = whole.substr(whole.rfind('\\') + 1);   // npos + 1 = 0: a drive, "d:"
        std::string clean;
        for (const char c : name)
        {
            const bool plain = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            if (clean.size() < Workspace::kMaxNameChars && (plain || clean.empty() || clean.back() != '_'))
            {
                clean += plain ? c : '_';
            }
        }
        return clean + "-" + hashOf(whole);
    }

    std::filesystem::path Workspace::privateFile() const
    {
        const std::string name = key(folder_);
        return privateRoot_.empty() || name.empty() ? std::filesystem::path() : privateRoot_ / name / "private.json5";
    }

    bool Workspace::sharedIsInside() const
    {
        return paths::isUnder(paths::CheckedPath::check(sharedFile().wstring()), paths::CheckedPath::check(folder_.wstring()));
    }

    SharedState Workspace::loadShared(std::vector<std::string>& notes) const
    {
        const std::string file = sharedFile().u8string();
        if (!sharedIsInside())
        {
            notes.push_back(file + " leads outside the folder; it is not used");
            return SharedState();
        }
        std::string text;
        if (!statefile::read(sharedFile(), text))
        {
            return SharedState();
        }
        SharedState state;
        json5::document document;
        if (json5::from_string(text, document) || json5::from_document(document, state))
        {
            notes.push_back(file + " cannot be read; it is not used");
            return SharedState();
        }
        std::vector<std::string> keys;
        findPermissionKeys(document, keys);
        if (!keys.empty())
        {
            std::string names;
            for (std::size_t i = 0; i < keys.size() && i < Workspace::kMaxKeysNamed; ++i)
            {
                names += (i == 0 ? "" : ", ") + keys[i];
            }
            notes.push_back(file + " has permissions in it (" + names + (keys.size() > Workspace::kMaxKeysNamed ? ", ..." : "") +
                            "); they are ignored: what you allow is never kept in the folder");
        }
        const SharedState defaults;
        for (int i = 0; i < newui::DockState::kDockCount; ++i)
        {
            float& size = state.docks.areas[i].size;
            size = std::isfinite(size) && size > 0.0f ? (std::min)(size, SharedState::kMaxAreaSize) : defaults.docks.areas[i].size;
        }
        if (state.tabs.size() > SharedState::kMaxTabs)
        {
            state.tabs.resize(SharedState::kMaxTabs);
        }
        return state;
    }

    PrivateState Workspace::loadPrivate(std::vector<std::string>& notes) const
    {
        const std::filesystem::path file = privateFile();
        std::string text;
        PrivateState state;
        if (file.empty() || !statefile::read(file, text))
        {
            return state;
        }
        if (json5::from_string(text, state))
        {
            notes.push_back(file.u8string() + " cannot be read; it is not used");
            return PrivateState();
        }
        if (state.folder != identity(folder_))
        {
            notes.push_back(file.u8string() + " is for another folder; it is not used");
            return PrivateState();
        }
        // A hand-edited view that can't be shown is dropped (the diagram opens at its default view).
        state.diagramViews.erase(std::remove_if(state.diagramViews.begin(), state.diagramViews.end(), [](const DiagramViewState& v) {
            return v.path.empty() || !std::isfinite(v.zoom) || v.zoom <= 0.0 || !std::isfinite(v.scrollX) || !std::isfinite(v.scrollY);
        }), state.diagramViews.end());
        if (state.diagramViews.size() > PrivateState::kMaxDiagramViews)
        {
            state.diagramViews.erase(state.diagramViews.begin(),
                                     state.diagramViews.end() - static_cast<std::ptrdiff_t>(PrivateState::kMaxDiagramViews));
        }
        return state;
    }

    bool Workspace::saveShared(const SharedState& state) const
    {
        std::error_code ec;
        if (folder_.empty() || !sharedIsInside() || !std::filesystem::is_directory(folder_, ec))
        {
            return false;
        }
        const std::filesystem::path own = folder_ / kFolderName;
        if (!std::filesystem::exists(own, ec) && !std::filesystem::create_directory(own, ec))
        {
            return false;
        }
        // The folder may be there for its scripts only (a clone, or made by hand).
        if (!std::filesystem::exists(own / ".gitignore", ec) && !std::filesystem::exists(sharedFile(), ec) &&
            !statefile::write(own / ".gitignore", kGitignore))
        {
            return false;
        }
        return statefile::write(sharedFile(), json5::to_string(state));
    }

    bool Workspace::savePrivate(PrivateState state) const
    {
        state.folder = identity(folder_);
        return statefile::write(privateFile(), json5::to_string(state));
    }

    bool migrateSession(const std::filesystem::path& sessionFile, const std::filesystem::path& privateRoot, Session& session,
                        std::vector<std::string>& notes)
    {
        if (session.version >= Session::kVersion)
        {
            return false;
        }
        session.version = Session::kVersion;
        std::string text;
        OldSession old;
        if (!statefile::read(sessionFile, text) || json5::from_string(text, old))
        {
            return false;
        }
        if (session.folder.empty())
        {
            return true;
        }
        session.addRecent(session.folder);
        const Workspace workspace(std::filesystem::u8path(session.folder), privateRoot);
        std::error_code ec;
        if (nonEmpty(old) && !std::filesystem::exists(workspace.privateFile(), ec))
        {
            PrivateState state;
            state.mcpApprovedFiles = old.mcpApprovedFiles;
            state.mcpApprovedDumps = old.mcpApprovedDumps;
            state.mcpApprovedReads = old.mcpApprovedReads;
            state.debugExe = old.debugExe;
            state.debugArgs = old.debugArgs;
            state.debugCwd = old.debugCwd;
            state.debugSymbols = old.debugSymbols;
            if (!workspace.savePrivate(state))
            {
                notes.push_back("could not move the approvals and the last debug launch of " + session.folder + " to " +
                                workspace.privateFile().u8string());
            }
        }
        if (!std::filesystem::exists(workspace.sharedFile(), ec))
        {
            SharedState state;
            state.docks = old.docks;
            state.buildPreset = old.buildPreset;
            state.buildTarget = old.buildTarget;
            if (!workspace.saveShared(state))
            {
                notes.push_back("could not move the layout and the build choices of " + session.folder + " to " + workspace.sharedFile().u8string());
            }
        }
        return true;
    }
}
