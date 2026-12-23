#pragma once

#include "sqlite_database.hpp"
#include "../../domain/rss_feed_item.hpp"

#include <sqlite3.h>
#include <chrono>
#include <stdexcept>
#include <string>
#include <vector>

namespace tf::infrastructure::persistence
{

class SqliteRssRepository
{
public:
    explicit SqliteRssRepository(SqliteDatabase& database) : db_(database) {}

    struct Feed
    {
        int64_t id;
        std::string url;
        int64_t last_poll_at;
        int64_t item_count;
    };

    Feed add_feed(const std::string& url)
    {
        execute("INSERT OR IGNORE INTO rss_feeds(url) VALUES(?)", [&](sqlite3_stmt* stmt) {
            sqlite3_bind_text(stmt, 1, url.c_str(), -1, SQLITE_TRANSIENT);
        });
        sqlite3_stmt* stmt = prepare("SELECT id, url, last_poll_at, item_count FROM rss_feeds WHERE url=?");
        sqlite3_bind_text(stmt, 1, url.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_ROW)
        {
            sqlite3_finalize(stmt);
            throw std::runtime_error("RSS feed lookup failed");
        }
        Feed feed{sqlite3_column_int64(stmt, 0), text(stmt, 1),
                  sqlite3_column_int64(stmt, 2), sqlite3_column_int64(stmt, 3)};
        sqlite3_finalize(stmt);
        return feed;
    }

    void remove_feed(const std::string& url)
    {
        execute("DELETE FROM rss_feed_items WHERE feed_url=?", [&](sqlite3_stmt* stmt) {
            sqlite3_bind_text(stmt, 1, url.c_str(), -1, SQLITE_TRANSIENT);
        });
        execute("DELETE FROM rss_feeds WHERE url=?", [&](sqlite3_stmt* stmt) {
            sqlite3_bind_text(stmt, 1, url.c_str(), -1, SQLITE_TRANSIENT);
        });
    }

    std::vector<Feed> feeds()
    {
        auto* stmt = prepare("SELECT id, url, last_poll_at, item_count FROM rss_feeds ORDER BY id");
        std::vector<Feed> result;
        while (sqlite3_step(stmt) == SQLITE_ROW)
            result.push_back({sqlite3_column_int64(stmt, 0), text(stmt, 1),
                              sqlite3_column_int64(stmt, 2), sqlite3_column_int64(stmt, 3)});
        sqlite3_finalize(stmt);
        return result;
    }

    bool contains(const std::string& feed_url, const std::string& link)
    {
        auto* stmt = prepare("SELECT 1 FROM rss_feed_items WHERE feed_url=? AND link=?");
        bind(stmt, 1, feed_url);
        bind(stmt, 2, link);
        const bool found = sqlite3_step(stmt) == SQLITE_ROW;
        sqlite3_finalize(stmt);
        return found;
    }

    void upsert(const tf::domain::RssFeedItem& item)
    {
        execute("INSERT INTO rss_feed_items(id,feed_url,title,link,description,enclosure_url,enclosure_size,published_at)"
                " VALUES(?,?,?,?,?,?,?,?) ON CONFLICT(feed_url,link) DO UPDATE SET "
                "title=excluded.title,description=excluded.description,enclosure_url=excluded.enclosure_url,"
                "enclosure_size=excluded.enclosure_size,published_at=excluded.published_at",
                [&](sqlite3_stmt* stmt) {
                    bind(stmt, 1, item.id);
                    bind(stmt, 2, item.feed_url);
                    bind(stmt, 3, item.title);
                    bind(stmt, 4, item.link);
                    bind(stmt, 5, item.description);
                    bind(stmt, 6, item.enclosure_url);
                    sqlite3_bind_int64(stmt, 7, item.enclosure_size);
                    sqlite3_bind_int64(stmt, 8, item.published_at);
                });
    }

    std::vector<tf::domain::RssFeedItem> items(const std::string& url)
    {
        auto* stmt = prepare("SELECT id,feed_url,title,link,description,enclosure_url,enclosure_size,published_at "
                             "FROM rss_feed_items WHERE feed_url=? ORDER BY published_at DESC, rowid DESC LIMIT 50");
        bind(stmt, 1, url);
        std::vector<tf::domain::RssFeedItem> result;
        while (sqlite3_step(stmt) == SQLITE_ROW)
            result.push_back({text(stmt, 0), text(stmt, 1), text(stmt, 2), text(stmt, 3),
                              text(stmt, 4), text(stmt, 5), sqlite3_column_int64(stmt, 6),
                              sqlite3_column_int64(stmt, 7)});
        sqlite3_finalize(stmt);
        return result;
    }

    void mark_polled(const std::string& url)
    {
        execute("UPDATE rss_feeds SET last_poll_at=?, item_count="
                "(SELECT COUNT(*) FROM rss_feed_items WHERE feed_url=?) WHERE url=?",
                [&](sqlite3_stmt* stmt) {
                    sqlite3_bind_int64(stmt, 1, std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
                    bind(stmt, 2, url);
                    bind(stmt, 3, url);
                });
    }

private:
    SqliteDatabase& db_;

    static std::string text(sqlite3_stmt* stmt, int column)
    {
        const auto* value = sqlite3_column_text(stmt, column);
        return value ? reinterpret_cast<const char*>(value) : "";
    }

    static void bind(sqlite3_stmt* stmt, int column, const std::string& value)
    {
        sqlite3_bind_text(stmt, column, value.c_str(), -1, SQLITE_TRANSIENT);
    }

    sqlite3_stmt* prepare(const char* sql)
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db_.handle()));
        return stmt;
    }

    template<typename Binder>
    void execute(const char* sql, Binder binder)
    {
        auto* stmt = prepare(sql);
        binder(stmt);
        const int status = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (status != SQLITE_DONE)
            throw std::runtime_error(sqlite3_errmsg(db_.handle()));
    }
};

} // namespace tf::infrastructure::persistence