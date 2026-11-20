#include "ObjectLookup.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace CodeToolsVsix
{
    namespace fs = std::filesystem;

    ObjectChoice chooseObjectFile(const std::vector<cmakemodel::ObjectFile>& candidates, const std::vector<std::string>& inputs,
                                  const std::string& preferred)
    {
        ObjectChoice choice;
        choice.status = ObjectChoice::Status::NotBuilt;
        if (candidates.empty()) {
            return choice;
        }
        for (const cmakemodel::ObjectFile& candidate : candidates) {
            choice.built.push_back(candidate.configuration);
        }
        std::sort(choice.built.begin(), choice.built.end());

        fs::file_time_type newest = fs::file_time_type::min();
        for (const std::string& input : inputs) {
            std::error_code ec;
            const fs::file_time_type time = fs::last_write_time(fs::u8path(input), ec);
            if (!ec) {
                newest = std::max(newest, time);
            }
        }

        const cmakemodel::ObjectFile* best = nullptr;
        const cmakemodel::ObjectFile* newestStale = nullptr;
        for (const cmakemodel::ObjectFile& candidate : candidates) {
            if (candidate.modified < newest) {
                if (newestStale == nullptr || candidate.modified > newestStale->modified) {
                    newestStale = &candidate;
                }
                continue;
            }
            const bool wins = best == nullptr || (candidate.configuration == preferred && best->configuration != preferred) ||
                              (candidate.configuration != preferred && best->configuration != preferred && candidate.modified > best->modified);
            if (wins) {
                best = &candidate;
            }
        }
        if (best != nullptr) {
            choice.status = ObjectChoice::Status::Found;
        } else {
            choice.status = ObjectChoice::Status::OutOfDate;
            best = newestStale;
        }
        choice.path = best->path;
        choice.configuration = best->configuration;
        return choice;
    }
}
