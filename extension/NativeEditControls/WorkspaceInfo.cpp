#include "WorkspaceInfo.h"

#include <cmakemodel/model.h>

#include <newui/runloop.h>

#include <algorithm>
#include <cctype>

namespace CodeToolsVsix
{
    cpptools::CompileFlags compileFlagsWithBuild(const std::string& path, const cmakemodel::CompileSettingsIndex* settings)
    {
        cpptools::CompileFlags flags = cpptools::compileFlagsFor(path);
        if (flags.forHost) {
            return flags;
        }
        const cmakemodel::CompileSettings* found = settings != nullptr ? settings->find(path) : nullptr;
        if (found != nullptr) {
            for (std::string& extra : found->toArgs()) flags.args.push_back(std::move(extra));
            const std::string target = "CMake target " + found->target;
            flags.origin = flags.origin.empty() ? target : flags.origin + " + " + target;
        }
        // As the build's INCLUDE: after every -I.
        const bool cl = std::find(flags.args.begin(), flags.args.end(), "--driver-mode=cl") != flags.args.end();
        for (const std::string& folder : WorkspaceInfo::instance().includeFolders()) {
            if (cl) {
                flags.args.push_back("-imsvc" + folder);
            } else {
                flags.args.push_back("-isystem");
                flags.args.push_back(folder);
            }
        }
        return flags;
    }

    void WorkspaceInfo::setCompileSettings(std::shared_ptr<const cmakemodel::CompileSettingsIndex> settings)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = std::move(settings);
        ++settingsVersion_;
    }

    void WorkspaceInfo::setIncludeFolders(std::vector<std::string> folders)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (folders != includeFolders_) {
            includeFolders_ = std::move(folders);
            ++settingsVersion_;
        }
    }

    void WorkspaceInfo::compileDatabaseChanged()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++settingsVersion_;
    }

    std::vector<std::string> WorkspaceInfo::includeFolders() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return includeFolders_;
    }

    unsigned WorkspaceInfo::compileSettingsVersion() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return settingsVersion_;
    }

    cpptools::CompileFlags WorkspaceInfo::compileFlagsFor(const std::string& path) const
    {
        std::shared_ptr<const cmakemodel::CompileSettingsIndex> settings;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            settings = settings_;
        }
        return compileFlagsWithBuild(path, settings.get());
    }

    WorkspaceInfo& WorkspaceInfo::instance()
    {
        static WorkspaceInfo info;
        return info;
    }

    void WorkspaceInfo::setRunLoop(newui::RunLoop* loop)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loop_ = loop;
    }

    void WorkspaceInfo::set(std::vector<std::string> roots, std::string configuration)
    {
        newui::RunLoop* loop = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (roots == roots_ && configuration == configuration_) {
                return;
            }
            roots_ = std::move(roots);
            configuration_ = std::move(configuration);
            loop = loop_;
        }
        // The listeners are read when this runs, on the loop's thread (where they are also added and
        // removed), so one disconnected since this call is not called.
        if (loop != nullptr) {
            loop->post([this]() { onChanged.syncCall(*this); });
        } else {
            onChanged.syncCall(*this);
        }
    }

    void WorkspaceInfo::setActiveFile(std::string path)
    {
        newui::RunLoop* loop = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (path == activeFile_) {
                return;
            }
            activeFile_ = std::move(path);
            loop = loop_;
        }
        if (loop != nullptr) {
            loop->post([this]() { onActiveFileChanged.syncCall(*this); });
        } else {
            onActiveFileChanged.syncCall(*this);
        }
    }

    std::string WorkspaceInfo::activeFile() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return activeFile_;
    }

    namespace
    {
        // Windows paths: the editor's and the index's may differ in the case of a drive letter or folder.
        std::string pathKey(std::string path)
        {
            for (char& c : path) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return path;
        }
    }

    std::map<std::string, std::shared_ptr<const std::string>> WorkspaceInfo::unsavedTexts() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::map<std::string, std::shared_ptr<const std::string>> all;
        for (const auto& entry : unsaved_) {
            all.emplace(entry.second.first, entry.second.second);
        }
        return all;
    }

    void WorkspaceInfo::setUnsavedText(const std::string& path, std::shared_ptr<const std::string> text)
    {
        newui::RunLoop* loop = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const std::string key = pathKey(path);
            if (text == nullptr) {
                if (unsaved_.erase(key) == 0) {
                    return;   // nothing held for this file (already given back)
                }
            } else {
                unsaved_[key] = { path, std::move(text) };
            }
            ++unsavedVersion_;
            loop = loop_;
        }
        if (loop != nullptr) {
            loop->post([this]() { onUnsavedChanged.syncCall(*this); });
        } else {
            onUnsavedChanged.syncCall(*this);
        }
    }

    std::shared_ptr<const std::string> WorkspaceInfo::unsavedText(const std::string& path) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = unsaved_.find(pathKey(path));
        return it != unsaved_.end() ? it->second.second : nullptr;
    }

    unsigned WorkspaceInfo::unsavedVersion() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return unsavedVersion_;
    }

    std::vector<std::string> WorkspaceInfo::roots() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return roots_;
    }

    std::string WorkspaceInfo::primaryRoot() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return roots_.empty() ? std::string() : roots_.front();
    }

    std::string WorkspaceInfo::configuration() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return configuration_;
    }
}
