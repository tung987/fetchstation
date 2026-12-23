#pragma once

#include "../../application/user_cookie_repository.hpp"
#include "sqlite_database.hpp"
#include <algorithm>
#include <cctype>
#include <sqlite3.h>

namespace tf::infrastructure::persistence
{

class SqliteUserCookieRepository final : public tf::application::UserCookieRepository
{
public:
    explicit SqliteUserCookieRepository(SqliteDatabase& db) : db_(db) {}

    bool create(const tf::domain::UserCookie& c) override
    {
        return execute("INSERT INTO user_cookies (id,user_id,name,value,domain,created_at) VALUES (?,?,?,?,?,?)", c);
    }

    std::optional<tf::domain::UserCookie> find_by_id(const std::string& id) override
    {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db_.handle(), "SELECT id,user_id,name,value,domain,created_at FROM user_cookies WHERE id=?", -1, &s, nullptr) != SQLITE_OK) return std::nullopt;
        bind(s, 1, id);
        std::optional<tf::domain::UserCookie> result;
        if (sqlite3_step(s) == SQLITE_ROW) result = read(s);
        sqlite3_finalize(s);
        return result;
    }

    std::vector<tf::domain::UserCookie> list_by_user(const std::string& id) override
    {
        sqlite3_stmt* s = nullptr;
        std::vector<tf::domain::UserCookie> result;
        if (sqlite3_prepare_v2(db_.handle(), "SELECT id,user_id,name,value,domain,created_at FROM user_cookies WHERE user_id=? ORDER BY domain,name,id", -1, &s, nullptr) != SQLITE_OK) return result;
        bind(s, 1, id);
        while (sqlite3_step(s) == SQLITE_ROW) result.push_back(read(s));
        sqlite3_finalize(s);
        return result;
    }

    bool update(const tf::domain::UserCookie& c) override
    {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db_.handle(), "UPDATE user_cookies SET name=?,value=?,domain=? WHERE id=? AND user_id=?", -1, &s, nullptr) != SQLITE_OK) return false;
        bind(s, 1, c.name); bind(s, 2, c.value); bind(s, 3, c.domain);
        bind(s, 4, c.id); bind(s, 5, c.user_id);
        return finish(s);
    }

    bool remove(const std::string& id, const std::string& user_id) override
    {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db_.handle(), "DELETE FROM user_cookies WHERE id=? AND user_id=?", -1, &s, nullptr) != SQLITE_OK) return false;
        bind(s, 1, id); bind(s, 2, user_id);
        return finish(s);
    }

    std::vector<tf::domain::UserCookie> get_for_domain(const std::string& user_id, const std::string& domain) override
    {
        std::string host = lower(domain);
        if (host.empty() || host.back() == '.') return {};
        std::vector<tf::domain::UserCookie> result;
        for (const auto& c : list_by_user(user_id))
        {
            std::string suffix = lower(c.domain);
            if (!suffix.empty() && suffix.front() == '.') suffix.erase(0, 1);
            if (suffix.empty()) continue;
            if (host == suffix || (host.size() > suffix.size() &&
                host.compare(host.size() - suffix.size(), suffix.size(), suffix) == 0 &&
                host[host.size() - suffix.size() - 1] == '.'))
                result.push_back(c);
        }
        return result;
    }

private:
    SqliteDatabase& db_;
    static std::string lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        return text;
    }
    static void bind(sqlite3_stmt* s, int i, const std::string& value)
    {
        sqlite3_bind_text(s, i, value.c_str(), -1, SQLITE_TRANSIENT);
    }
    bool finish(sqlite3_stmt* s)
    {
        bool ok = sqlite3_step(s) == SQLITE_DONE && sqlite3_changes(db_.handle()) > 0;
        sqlite3_finalize(s);
        return ok;
    }
    static tf::domain::UserCookie read(sqlite3_stmt* s)
    {
        tf::domain::UserCookie c;
        c.id = reinterpret_cast<const char*>(sqlite3_column_text(s, 0));
        c.user_id = reinterpret_cast<const char*>(sqlite3_column_text(s, 1));
        c.name = reinterpret_cast<const char*>(sqlite3_column_text(s, 2));
        c.value = reinterpret_cast<const char*>(sqlite3_column_text(s, 3));
        c.domain = reinterpret_cast<const char*>(sqlite3_column_text(s, 4));
        c.created_at = sqlite3_column_int64(s, 5);
        return c;
    }
    bool execute(const char* sql, const tf::domain::UserCookie& c)
    {
        sqlite3_stmt* s = nullptr;
        if (sqlite3_prepare_v2(db_.handle(), sql, -1, &s, nullptr) != SQLITE_OK) return false;
        bind(s, 1, c.id); bind(s, 2, c.user_id); bind(s, 3, c.name);
        bind(s, 4, c.value); bind(s, 5, c.domain);
        sqlite3_bind_int64(s, 6, c.created_at);
        return finish(s);
    }
};

} // namespace tf::infrastructure::persistence
