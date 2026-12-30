#pragma once

#include "../domain/user.hpp"

#include <optional>
#include <string>

namespace tf::application
{

class UserRepository
{
public:
    virtual ~UserRepository() = default;

    virtual void save(const tf::domain::User& user) = 0;
    virtual bool create(const tf::domain::User& user) = 0;
    virtual bool update(const std::string& user_id, const std::string& email, const std::string& role) = 0;
    virtual bool set_storage_limit(const std::string&, int /*gigabytes*/) { return false; }
    // False when somebody else has that name.
    virtual bool rename(const std::string& /*user_id*/, const std::string& /*username*/) { return false; }
    virtual bool delete_user(const std::string& user_id) = 0;
    virtual std::optional<tf::domain::User> find_by_id(const std::string& id) = 0;
    virtual std::optional<tf::domain::User> find_by_username(const std::string& username) = 0;
    virtual std::vector<tf::domain::User> list_all() = 0;
};

} // namespace tf::application