#pragma once

#include "sqlite_database.hpp"

#include <sqlite3.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace tf::infrastructure::persistence
{

struct Link
{
    std::string id;
    std::string url;
    std::string name;
    int sort_order = 0;
};

class SqliteLinkRepository
{
public:
    explicit SqliteLinkRepository(SqliteDatabase& database) : database_(database) {}

    std::vector<Link> list()
    {
        auto* stmt = prepare("SELECT id,url,name,sort_order FROM links ORDER BY sort_order,name,id");
        std::vector<Link> links;
        while (sqlite3_step(stmt) == SQLITE_ROW)
        {
            links.push_back({
                text(stmt, 0),
                text(stmt, 1),
                text(stmt, 2),
                sqlite3_column_int(stmt, 3)
            });
        }
        sqlite3_finalize(stmt);
        return links;
    }

    bool create(const Link& link)
    {
        auto* stmt = prepare(
            "INSERT INTO links(id,url,name,sort_order) VALUES(?,?,?,?)");
        bind(stmt, 1, link.id);
        bind(stmt, 2, link.url);
        bind(stmt, 3, link.name);
        sqlite3_bind_int(stmt, 4, link.sort_order);
        const int result = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        return result == SQLITE_DONE;
    }

    bool update(const Link& link)
    {
        auto* stmt = prepare(
            "UPDATE links SET url=?,name=?,sort_order=? WHERE id=?");
        bind(stmt, 1, link.url);
        bind(stmt, 2, link.name);
        sqlite3_bind_int(stmt, 3, link.sort_order);
        bind(stmt, 4, link.id);
        const int result = sqlite3_step(stmt);
        const bool updated = result == SQLITE_DONE && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(stmt);
        return updated;
    }

    bool remove(const std::string& id)
    {
        auto* stmt = prepare("DELETE FROM links WHERE id=?");
        bind(stmt, 1, id);
        const int result = sqlite3_step(stmt);
        const bool removed = result == SQLITE_DONE && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(stmt);
        return removed;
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

} // namespace tf::infrastructure::persistence