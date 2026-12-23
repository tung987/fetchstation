#pragma once

#include "../../application/remember_token_repository.hpp"
#include "sqlite_database.hpp"
#include <chrono>

namespace tf::infrastructure::persistence
{
class SqliteRememberTokenRepository final : public tf::application::RememberTokenRepository
{
public:
    explicit SqliteRememberTokenRepository(SqliteDatabase& database) : database_(database) {}

    void save(const tf::domain::RememberToken& token) override
    {
        sqlite3_stmt* stmt = nullptr;
        constexpr auto sql = "INSERT OR REPLACE INTO remember_tokens (token,user_id,created_at,expires_at) VALUES (?,?,?,?)";
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK) return;
        sqlite3_bind_text(stmt, 1, token.token.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, token.user_id.c_str(), -1, SQLITE_TRANSIENT);
        const auto created = std::chrono::duration_cast<std::chrono::milliseconds>(token.created_at.time_since_epoch()).count();
        const auto expires = std::chrono::duration_cast<std::chrono::milliseconds>(token.expires_at.time_since_epoch()).count();
        sqlite3_bind_int64(stmt, 3, created);
        sqlite3_bind_int64(stmt, 4, expires);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    std::optional<tf::domain::RememberToken> find_by_token(const std::string& token) override
    {
        sqlite3_stmt* stmt = nullptr;
        constexpr auto sql = "SELECT user_id,created_at,expires_at FROM remember_tokens WHERE token=?";
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK) return std::nullopt;
        sqlite3_bind_text(stmt, 1, token.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_ROW)
        {
            sqlite3_finalize(stmt);
            return std::nullopt;
        }
        tf::domain::RememberToken result;
        result.token = token;
        result.user_id = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        result.created_at = std::chrono::system_clock::time_point(std::chrono::milliseconds(sqlite3_column_int64(stmt, 1)));
        result.expires_at = std::chrono::system_clock::time_point(std::chrono::milliseconds(sqlite3_column_int64(stmt, 2)));
        sqlite3_finalize(stmt);
        return result;
    }

    void remove(const std::string& token) override
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), "DELETE FROM remember_tokens WHERE token=?", -1, &stmt, nullptr) != SQLITE_OK) return;
        sqlite3_bind_text(stmt, 1, token.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    void remove_for_user(const std::string& user_id) override
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), "DELETE FROM remember_tokens WHERE user_id=?", -1, &stmt, nullptr) != SQLITE_OK) return;
        sqlite3_bind_text(stmt, 1, user_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    void remove_expired() override
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), "DELETE FROM remember_tokens WHERE expires_at <= ?", -1, &stmt, nullptr) != SQLITE_OK) return;
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        sqlite3_bind_int64(stmt, 1, now);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

private:
    SqliteDatabase& database_;
};
}
