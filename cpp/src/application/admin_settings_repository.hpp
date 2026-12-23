#pragma once
#include <map>
#include <string>

namespace tf::application
{
class AdminSettingsRepository
{
public:
    using Settings = std::map<std::string, std::string>;
    using AllSettings = std::map<std::string, Settings>;
    virtual ~AdminSettingsRepository() = default;
    virtual Settings get(const std::string& category) = 0;
    virtual void set(const std::string& category, const std::string& key,
                     const std::string& value) = 0;
    virtual AllSettings get_all() = 0;
    virtual void clear(const std::string& category) = 0;
};
}