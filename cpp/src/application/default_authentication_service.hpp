#pragma once

#include "authentication_service.hpp"
#include "password_hasher.hpp"
#include "session_repository.hpp"
#include "remember_token_repository.hpp"
#include "user_repository.hpp"

#include <string>
#include <optional>
#include <random>

namespace tf::application
{

class DefaultAuthenticationService final : public AuthenticationService
{
public:
    DefaultAuthenticationService(
        UserRepository& user_repository,
        SessionRepository& session_repository,
        PasswordHasher& password_hasher,
        RememberTokenRepository* remember_tokens = nullptr)
        : user_repository_(user_repository),
          session_repository_(session_repository),
          password_hasher_(password_hasher),
          remember_tokens_(remember_tokens)
    {
    }

    std::optional<tf::domain::Session> login(
        const std::string& username,
        const std::string& password) override
    {
        auto user = user_repository_.find_by_username(username);
        if (!user.has_value())
        {
            password_hasher_.hash(password);  // As slow as a wrong password, so that the time tells nothing
            return std::nullopt;
        }

        if (!password_hasher_.verify(password, user->password_hash))
        {
            return std::nullopt;
        }

        if (password_hasher_.needs_rehash(user->password_hash))
        {
            user->password_hash = password_hasher_.hash(password);
            user_repository_.save(*user);
        }

        return create_session(user->id);
    }

    std::optional<std::string> create_remember_token(const std::string& user_id) override
    {
        if (!remember_tokens_ || !user_repository_.find_by_id(user_id)) return std::nullopt;
        tf::domain::RememberToken token;
        token.user_id = user_id;
        token.token = generate_session_id() + generate_session_id();
        token.created_at = std::chrono::system_clock::now();
        token.expires_at = token.created_at + std::chrono::hours(24 * 30);
        remember_tokens_->save(token);
        return token.token;
    }

    std::optional<tf::domain::Session> login_with_remember_token(const std::string& token) override
    {
        if (!remember_tokens_ || token.empty()) return std::nullopt;
        remember_tokens_->remove_expired();
        auto record = remember_tokens_->find_by_token(token);
        if (!record || record->expires_at <= std::chrono::system_clock::now() ||
            !user_repository_.find_by_id(record->user_id)) return std::nullopt;
        return create_session(record->user_id);
    }

    void revoke_remember_token(const std::string& token) override
    {
        if (remember_tokens_ && !token.empty()) remember_tokens_->remove(token);
    }

    void end_other_sessions(const std::string& user_id, const std::string& kept_session_id) override
    {
        for (const auto& session : session_repository_.list())
            if (session.user_id == user_id && session.id != kept_session_id) session_repository_.remove(session.id);
        if (remember_tokens_) remember_tokens_->remove_for_user(user_id);
    }

    void cleanup_remember_tokens() override
    {
        if (remember_tokens_) remember_tokens_->remove_expired();
    }

    std::optional<tf::domain::Session> create_session(const std::string& user_id)
    {
        std::string session_id = generate_session_id();

        tf::domain::Session session;
        session.id = session_id;
        session.user_id = user_id;
        session.created_at = std::chrono::system_clock::now();
        session.expires_at = session.created_at + kSessionDuration;

        session_repository_.save(session);
        return session;
    }

    void logout(const tf::domain::Session& session) override
    {
        session_repository_.remove(session.id);
    }

    std::optional<tf::domain::User> authenticate_session(
        const std::string& session_id) override
    {
        auto session = session_repository_.find_by_id(session_id);
        if (!session.has_value())
        {
            return std::nullopt;
        }

        // Check expiration
        if (std::chrono::system_clock::now() > session->expires_at)
        {
            session_repository_.remove(session->id);
            return std::nullopt;
        }

        return user_repository_.find_by_id(session->user_id);
    }

private:
    UserRepository& user_repository_;
    SessionRepository& session_repository_;
    PasswordHasher& password_hasher_;
    RememberTokenRepository* remember_tokens_;

    static constexpr auto kSessionDuration = std::chrono::hours(24);

    static std::string generate_session_id()
    {
        std::random_device device;
        constexpr char hex[] = "0123456789abcdef";
        std::string result;
        result.reserve(64);
        for (int i = 0; i < 32; ++i)
        {
            const auto byte = static_cast<unsigned char>(device());
            result += hex[byte >> 4];
            result += hex[byte & 0x0f];
        }
        return result;
    }
};

} // namespace tf::application