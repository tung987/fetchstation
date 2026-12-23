#pragma once

#include "../domain/remember_token.hpp"
#include <optional>
#include <string>

namespace tf::application
{
class RememberTokenRepository
{
public:
    virtual ~RememberTokenRepository() = default;
    virtual void save(const tf::domain::RememberToken& token) = 0;
    virtual std::optional<tf::domain::RememberToken> find_by_token(const std::string& token) = 0;
    virtual void remove(const std::string& token) = 0;
    virtual void remove_for_user(const std::string& user_id) = 0;
    virtual void remove_expired() = 0;
};
}
