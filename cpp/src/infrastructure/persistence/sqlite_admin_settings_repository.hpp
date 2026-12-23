#pragma once
#include "../../application/admin_settings_repository.hpp"
#include "sqlite_database.hpp"
#include <sqlite3.h>
#include <stdexcept>

namespace tf::infrastructure::persistence
{
class SqliteAdminSettingsRepository final : public tf::application::AdminSettingsRepository
{
public:
    explicit SqliteAdminSettingsRepository(SqliteDatabase& database) : database_(database) {}

    Settings get(const std::string& category) override
    {
        Settings values;
        sqlite3_stmt* stmt = prepare("SELECT key,value FROM admin_settings WHERE category=?");
        bind(stmt, 1, category);
        while (sqlite3_step(stmt) == SQLITE_ROW)
            values.emplace(text(stmt, 0), text(stmt, 1));
        sqlite3_finalize(stmt);
        return values;
    }

    void set(const std::string& category, const std::string& key,
             const std::string& value) override
    {
        sqlite3_stmt* stmt = prepare(
            "INSERT INTO admin_settings(category,key,value) VALUES(?,?,?) "
            "ON CONFLICT(category,key) DO UPDATE SET value=excluded.value");
        bind(stmt, 1, category);
        bind(stmt, 2, key);
        bind(stmt, 3, value);
        const int result = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (result != SQLITE_DONE) throw std::runtime_error("Could not store admin setting");
    }

    AllSettings get_all() override
    {
        AllSettings values;
        sqlite3_stmt* stmt = prepare("SELECT category,key,value FROM admin_settings");
        while (sqlite3_step(stmt) == SQLITE_ROW)
            values[text(stmt, 0)][text(stmt, 1)] = text(stmt, 2);
        sqlite3_finalize(stmt);
        return values;
    }

    void clear(const std::string& category) override
    {
        sqlite3_stmt* stmt = prepare("DELETE FROM admin_settings WHERE category=?");
        bind(stmt, 1, category);
        const int result = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (result != SQLITE_DONE) throw std::runtime_error("Could not clear admin settings");
    }

private:
    SqliteDatabase& database_;
    sqlite3_stmt* prepare(const char* sql)
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(database_.handle()));
        return stmt;
    }
    static void bind(sqlite3_stmt* stmt, int index, const std::string& value)
    {
        sqlite3_bind_text(stmt, index, value.c_str(), -1, SQLITE_TRANSIENT);
    }
    static std::string text(sqlite3_stmt* stmt, int index)
    {
        const auto* value = sqlite3_column_text(stmt, index);
        return value ? reinterpret_cast<const char*>(value) : "";
    }
};
}