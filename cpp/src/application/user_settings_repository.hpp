#pragma once

#include "../domain/user_settings.hpp"

#include <optional>
#include <string>

namespace tf::application
{

class UserSettingsRepository
{
public:
    virtual ~UserSettingsRepository() = default;

    virtual void save(const tf::domain::UserSettings& settings) = 0;
    virtual std::optional<tf::domain::UserSettings> find_by_user_id(const std::string& user_id) = 0;
};

} // namespace tf::application