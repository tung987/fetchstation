#pragma once

#include "../domain/user_cookie.hpp"
#include <optional>
#include <string>
#include <vector>

namespace tf::application
{

class UserCookieRepository
{
public:
    virtual ~UserCookieRepository() = default;
    virtual bool create(const tf::domain::UserCookie& cookie) = 0;
    virtual std::optional<tf::domain::UserCookie> find_by_id(const std::string& id) = 0;
    virtual std::vector<tf::domain::UserCookie> list_by_user(const std::string& user_id) = 0;
    virtual bool update(const tf::domain::UserCookie& cookie) = 0;
    virtual bool remove(const std::string& id, const std::string& user_id) = 0;
    virtual std::vector<tf::domain::UserCookie> get_for_domain(const std::string& user_id, const std::string& domain) = 0;
};

} // namespace tf::application