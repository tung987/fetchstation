#pragma once

#include "../../application/user_repository.hpp"
#include "sqlite_database.hpp"

namespace tf::infrastructure::persistence
{

class SqliteUserRepository final : public tf::application::UserRepository
{
public:
    explicit SqliteUserRepository(SqliteDatabase& database)
        : database_(database)
    {
    }

    void save(const tf::domain::User& user) override
    {
        constexpr const char* sql =
            "INSERT OR REPLACE INTO users "
            "(id, username, password_hash, role, email, must_change_password, storage_limit_gb) "
            "VALUES (?, ?, ?, ?, ?, ?, ?);";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);

        sqlite3_bind_text(statement, 1, user.id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, user.username.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 3, user.password_hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 4, user.role == tf::domain::UserRole::Admin ? "Admin" : "User", -1, SQLITE_TRANSIENT);

        sqlite3_bind_text(statement, 5, user.email.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement, 6, user.must_change_password);
        sqlite3_bind_int(statement, 7, user.storage_limit_gb);
        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

    bool create(const tf::domain::User& user) override
    {
        constexpr const char* sql =
            "INSERT INTO users (id, username, password_hash, role, email, must_change_password, storage_limit_gb) VALUES (?, ?, ?, ?, ?, ?, ?)";
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(statement, 1, user.id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, user.username.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 3, user.password_hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 4, user.role == tf::domain::UserRole::Admin ? "Admin" : "User", -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 5, user.email.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement, 6, user.must_change_password);
        sqlite3_bind_int(statement, 7, user.storage_limit_gb);
        const bool success = sqlite3_step(statement) == SQLITE_DONE;
        sqlite3_finalize(statement);
        return success;
    }

    bool update(const std::string& user_id, const std::string& email, const std::string& role) override
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(),
                               "UPDATE users SET email = ?, role = ? WHERE id = ?",
                               -1, &statement, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(statement, 1, email.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, role.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 3, user_id.c_str(), -1, SQLITE_TRANSIENT);
        const bool success = sqlite3_step(statement) == SQLITE_DONE
                             && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(statement);
        return success;
    }

    bool set_storage_limit(const std::string& user_id, int gigabytes) override
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), "UPDATE users SET storage_limit_gb = ? WHERE id = ?",
                               -1, &statement, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_int(statement, 1, gigabytes);
        sqlite3_bind_text(statement, 2, user_id.c_str(), -1, SQLITE_TRANSIENT);
        const bool success = sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(statement);
        return success;
    }

    bool rename(const std::string& user_id, const std::string& username) override
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(),
                               "UPDATE users SET username = ?1 WHERE id = ?2 "
                               "AND NOT EXISTS (SELECT 1 FROM users WHERE username = ?1 AND id <> ?2)",
                               -1, &statement, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(statement, 1, username.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, user_id.c_str(), -1, SQLITE_TRANSIENT);
        const bool success = sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(statement);
        return success;
    }

    bool delete_user(const std::string& user_id) override
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), "DELETE FROM users WHERE id = ?",
                               -1, &statement, nullptr) != SQLITE_OK)
            return false;
        sqlite3_bind_text(statement, 1, user_id.c_str(), -1, SQLITE_TRANSIENT);
        const bool success = sqlite3_step(statement) == SQLITE_DONE
                             && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(statement);
        return success;
    }

    std::optional<tf::domain::User> find_by_id(const std::string& id) override
    {
        constexpr const char* sql =
            "SELECT id, username, password_hash, role, email, must_change_password, storage_limit_gb "
            "FROM users WHERE id = ?;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);
        sqlite3_bind_text(statement, 1, id.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(statement) != SQLITE_ROW)
        {
            sqlite3_finalize(statement);
            return std::nullopt;
        }

        tf::domain::User user;
        user.id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        user.username = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
        user.password_hash = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
        const auto* role = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));
        user.role = (role != nullptr && std::string(role) == "Admin")
                        ? tf::domain::UserRole::Admin
                        : tf::domain::UserRole::User;

        const auto* email = sqlite3_column_text(statement, 4);
        user.email = email ? reinterpret_cast<const char*>(email) : "";
        user.must_change_password = sqlite3_column_int(statement, 5) != 0;
        user.storage_limit_gb = sqlite3_column_int(statement, 6);
        sqlite3_finalize(statement);
        return user;
    }

    std::optional<tf::domain::User> find_by_username(const std::string& username) override
    {
        constexpr const char* sql =
            "SELECT id, username, password_hash, role, email, must_change_password, storage_limit_gb "
            "FROM users WHERE username = ?;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);
        sqlite3_bind_text(statement, 1, username.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(statement) != SQLITE_ROW)
        {
            sqlite3_finalize(statement);
            return std::nullopt;
        }

        tf::domain::User user;
        user.id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        user.username = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
        user.password_hash = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
        const auto* role = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));
        user.role = (role != nullptr && std::string(role) == "Admin")
                        ? tf::domain::UserRole::Admin
                        : tf::domain::UserRole::User;

        const auto* email = sqlite3_column_text(statement, 4);
        user.email = email ? reinterpret_cast<const char*>(email) : "";
        user.must_change_password = sqlite3_column_int(statement, 5) != 0;
        user.storage_limit_gb = sqlite3_column_int(statement, 6);
        sqlite3_finalize(statement);
        return user;
    }

    std::vector<tf::domain::User> list_all() override
    {
        constexpr const char* sql =
            "SELECT id, username, password_hash, role, email, must_change_password, storage_limit_gb "
            "FROM users ORDER BY username;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);

        std::vector<tf::domain::User> users;

        while (sqlite3_step(statement) == SQLITE_ROW)
        {
            tf::domain::User user;
            user.id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
            user.username = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
            user.password_hash = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
            const auto* role = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));
            user.role = (role != nullptr && std::string(role) == "Admin")
                            ? tf::domain::UserRole::Admin
                            : tf::domain::UserRole::User;

            const auto* email = sqlite3_column_text(statement, 4);
            user.email = email ? reinterpret_cast<const char*>(email) : "";
            user.must_change_password = sqlite3_column_int(statement, 5) != 0;
        user.storage_limit_gb = sqlite3_column_int(statement, 6);
            users.push_back(std::move(user));
        }

        sqlite3_finalize(statement);
        return users;
    }

private:
    SqliteDatabase& database_;
};

} // namespace tf::infrastructure::persistence