#include "SettingsFile.h"

#include "Settings.h"

#include <json5/json5_input.hpp>

#include <newui/utils.h>

#include <cmath>
#include <fstream>
#include <map>
#include <sstream>

namespace CodeToolsVsix
{
    std::filesystem::path SettingsFile::defaultPath()
    {
        const std::string folder = newui::SpecialFolders::roamingAppData();
        return folder.empty() ? std::filesystem::path() : std::filesystem::u8path(folder) / "codetools++" / "settings.json5";
    }

    SettingsFile::SettingsFile(Settings& settings, std::filesystem::path path) : settings_(settings), path_(std::move(path)) {}

    void SettingsFile::flatten(const std::string& path, const json5::value& object, std::map<std::string, std::wstring>& values,
                               std::vector<std::string>& problems)
    {
        for (const auto& [name, value] : json5::object_view(object))
        {
            const std::string key = path + name;
            if (value.is_object())
            {
                flatten(key + ".", value, values, problems);
            }
            else if (value.is_string())
            {
                values[key] = newui::utf8ToWide(value.get_c_str());
            }
            else if (value.is_boolean())
            {
                values[key] = value.get_bool() ? L"true" : L"false";
            }
            else if (value.is_number())
            {
                const double n = value.get<double>();
                values[key] = n == std::floor(n) && std::abs(n) < 1e15 ? std::to_wstring(static_cast<long long>(n)) : std::to_wstring(n);
            }
            else
            {
                problems.push_back(key.substr(std::string(kKeyPrefix).size()) + ": the value must be a string, number, boolean or object");
            }
        }
    }

    std::vector<std::string> SettingsFile::load()
    {
        std::vector<std::string> problems;
        std::map<std::string, std::wstring> values;
        std::error_code ec;
        if (!path_.empty() && std::filesystem::exists(path_, ec))
        {
            std::ifstream in(path_, std::ios::binary);
            std::stringstream text;
            text << in.rdbuf();
            std::string content = text.str();
            if (content.rfind("\xEF\xBB\xBF", 0) == 0)
            {
                content.erase(0, 3);
            }
            if (!in)
            {
                problems.push_back(path_.u8string() + ": cannot be read; settings unchanged");
                return problems;
            }
            if (content.find_first_not_of(" \t\r\n") == std::string::npos)
            {
                content = "{}";
            }
            json5::document doc;
            const json5::error error = json5::from_string(content, doc);
            if (error.type != json5::error::none || !doc.is_object())
            {
                const std::string where = error.type != json5::error::none ? " (line " + std::to_string(error.line) + ")" : "";
                problems.push_back(path_.u8string() + ": not a JSON5 object" + where + "; settings unchanged");
                return problems;
            }
            flatten(kKeyPrefix, doc, values, problems);
        }
        for (const std::string& key : loaded_)
        {
            if (values.count(key) == 0)
            {
                settings_.reset(key);
            }
        }
        loaded_.clear();
        for (const auto& [key, value] : values)
        {
            settings_.set(key, value);
            loaded_.insert(key);
        }
        return problems;
    }
}
