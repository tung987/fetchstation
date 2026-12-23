#pragma once

#include "../../application/session_repository.hpp"
#include "sqlite_database.hpp"

#include <vector>

namespace tf::infrastructure::persistence
{

class SqliteSessionRepository final : public tf::application::SessionRepository
{
public:
    explicit SqliteSessionRepository(SqliteDatabase& database)
        : database_(database)
    {
    }

    void save(const tf::domain::Session& session) override
    {
        constexpr const char* sql =
            "INSERT OR REPLACE INTO sessions "
            "(id, user_id, created_at, expires_at) "
            "VALUES (?, ?, ?, ?);";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);

        sqlite3_bind_text(statement, 1, session.id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, session.user_id.c_str(), -1, SQLITE_TRANSIENT);

        const auto created = std::chrono::duration_cast<std::chrono::milliseconds>(
            session.created_at.time_since_epoch()).count();
        const auto expires = std::chrono::duration_cast<std::chrono::milliseconds>(
            session.expires_at.time_since_epoch()).count();

        sqlite3_bind_int64(statement, 3, static_cast<sqlite3_int64>(created));
        sqlite3_bind_int64(statement, 4, static_cast<sqlite3_int64>(expires));

        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

    std::optional<tf::domain::Session> find_by_id(const std::string& id) override
    {
        constexpr const char* sql =
            "SELECT user_id, created_at, expires_at FROM sessions WHERE id = ?;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);
        sqlite3_bind_text(statement, 1, id.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(statement) != SQLITE_ROW)
        {
            sqlite3_finalize(statement);
            return std::nullopt;
        }

        tf::domain::Session session;
        session.id = id;
        session.user_id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));

        const auto created_ms = sqlite3_column_int64(statement, 1);
        const auto expires_ms = sqlite3_column_int64(statement, 2);

        session.created_at = std::chrono::system_clock::time_point{std::chrono::milliseconds(created_ms)};
        session.expires_at = std::chrono::system_clock::time_point{std::chrono::milliseconds(expires_ms)};

        sqlite3_finalize(statement);
        return session;
    }

    void remove(const std::string& id) override
    {
        constexpr const char* sql = "DELETE FROM sessions WHERE id = ?;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);
        sqlite3_bind_text(statement, 1, id.c_str(), -1, SQLITE_TRANSIENT);

        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

    std::vector<tf::domain::Session> list() override
    {
        constexpr const char* sql =
            "SELECT id, user_id, created_at, expires_at FROM sessions ORDER BY id;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);

        std::vector<tf::domain::Session> sessions;

        while (sqlite3_step(statement) == SQLITE_ROW)
        {
            tf::domain::Session session;
            session.id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
            session.user_id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));

            const auto created_ms = sqlite3_column_int64(statement, 2);
            const auto expires_ms = sqlite3_column_int64(statement, 3);

            session.created_at = std::chrono::system_clock::time_point{std::chrono::milliseconds(created_ms)};
            session.expires_at = std::chrono::system_clock::time_point{std::chrono::milliseconds(expires_ms)};

            sessions.push_back(std::move(session));
        }

        sqlite3_finalize(statement);
        return sessions;
    }

private:
    SqliteDatabase& database_;
};

} // namespace tf::infrastructure::persistence