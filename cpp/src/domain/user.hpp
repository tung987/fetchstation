#pragma once

#include <string>

namespace tf::domain
{

enum class UserRole
{
    User,
    Admin
};

struct User
{
    std::string id;
    std::string username;
    std::string password_hash;
    std::string email;
    UserRole role{UserRole::User};
    bool must_change_password{false};  // Set for the initial account; nothing else is allowed before
    int storage_limit_gb{0};           // Zero is unlimited
};

} // namespace tf::domain