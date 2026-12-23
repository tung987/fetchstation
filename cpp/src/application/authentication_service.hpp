#pragma once

#include "../domain/session.hpp"
#include "../domain/user.hpp"

#include <optional>
#include <string>

namespace tf::application
{

class AuthenticationService
{
public:
    virtual ~AuthenticationService() = default;

    virtual std::optional<tf::domain::Session> login(
        const std::string& username,
        const std::string& password) = 0;

    virtual void logout(const tf::domain::Session& session) = 0;

    virtual std::optional<std::string> create_remember_token(const std::string&) { return std::nullopt; }
    virtual std::optional<tf::domain::Session> login_with_remember_token(const std::string&) { return std::nullopt; }
    virtual void revoke_remember_token(const std::string&) {}
    virtual void cleanup_remember_tokens() {}
    // Signs the user out everywhere except in the given session
    virtual void end_other_sessions(const std::string&, const std::string&) {}

    virtual std::optional<tf::domain::User> authenticate_session(
        const std::string& session_id) = 0;
};

} // namespace tf::application