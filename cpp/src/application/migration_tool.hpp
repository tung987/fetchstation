#pragma once

#include "infrastructure/persistence/sqlite_database.hpp"

#include <sqlite3.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tf::application
{

// Imports mysqldump INSERT statements, without executing any SQL from the dump.
class MigrationTool
{
public:
    using UserMap = std::map<std::string, std::string>;

    struct Counts
    {
        int users = 0;
        int transfers = 0;
        int unowned_transfers = 0;     // Given to an administrator
        int incomplete_transfers = 0;  // Imported without a usable link
        int cookies = 0;
        int messages = 0;
        int rss_feeds = 0;
        int profiles = 0;
        int settings = 0;
        int snapshots = 0;
    };

    explicit MigrationTool(infrastructure::persistence::SqliteDatabase& database)
        : db_(database.handle()) {}

    Counts run_all(const std::string& dump_path)
    {
        const auto rows = parse_dump(dump_path);
        execute("BEGIN IMMEDIATE");
        try
        {
            Counts result;
            UserMap users;
            import_users(rows, users, result);
            import_transfers(rows, users, result);
            import_cookies(rows, users, result);
            import_messages(rows, users, result);
            import_rss_feeds(rows, result);
            import_profiles(rows, users, result);
            import_settings(rows, result);
            import_totals(rows, users, result);
            execute("COMMIT");
            return result;
        }
        catch (...)
        {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    }

    UserMap import_users(const std::string& path)
    {
        UserMap users;
        Counts counts;
        import_users(parse_dump(path), users, counts);
        return users;
    }

    void import_transfers(const std::string& path, const UserMap& users)
    {
        Counts counts;
        import_transfers(parse_dump(path), users, counts);
    }

    void import_cookies(const std::string& path, const UserMap& users)
    {
        Counts counts;
        import_cookies(parse_dump(path), users, counts);
    }

    void import_messages(const std::string& path, const UserMap& users)
    {
        Counts counts;
        import_messages(parse_dump(path), users, counts);
    }

    void import_rss_feeds(const std::string& path)
    {
        Counts counts;
        import_rss_feeds(parse_dump(path), counts);
    }

    void import_profiles(const std::string& path, const UserMap& users)
    {
        Counts counts;
        import_profiles(parse_dump(path), users, counts);
    }

    void import_settings(const std::string& path)
    {
        Counts counts;
        import_settings(parse_dump(path), counts);
    }

private:
    using Row = std::vector<std::string>;
    using Tables = std::map<std::string, std::vector<Row>>;
    sqlite3* db_;

    static bool space(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }

    static void skip_space(const std::string& text, size_t& pos)
    {
        while (pos < text.size() && space(text[pos])) ++pos;
    }

    static std::string identifier(const std::string& text, size_t& pos)
    {
        skip_space(text, pos);
        const bool quoted = pos < text.size() && text[pos] == '`';
        if (quoted) ++pos;
        const size_t start = pos;
        while (pos < text.size() &&
               (std::isalnum(static_cast<unsigned char>(text[pos])) || text[pos] == '_')) ++pos;
        if (start == pos || (quoted && (pos == text.size() || text[pos++] != '`')))
            throw std::runtime_error("Invalid SQL identifier");
        return text.substr(start, pos - start);
    }

    static Row parse_row(const std::string& text, size_t& pos)
    {
        if (pos == text.size() || text[pos++] != '(')
            throw std::runtime_error("Expected SQL row");
        Row row;
        while (true)
        {
            skip_space(text, pos);
            std::string value;
            if (pos >= text.size()) throw std::runtime_error("Unterminated SQL row");
            if (text[pos] == '\'')
            {
                ++pos;
                bool closed = false;
                while (pos < text.size())
                {
                    const char c = text[pos++];
                    if (c == '\\')
                    {
                        if (pos == text.size()) throw std::runtime_error("Invalid SQL escape");
                        const char escaped = text[pos++];
                        switch (escaped)
                        {
                        case '0': value += '\0'; break;
                        case 'n': value += '\n'; break;
                        case 'r': value += '\r'; break;
                        case 't': value += '\t'; break;
                        case 'Z': value += '\x1a'; break;
                        default: value += escaped; break;
                        }
                    }
                    else if (c == '\'')
                    {
                        if (pos < text.size() && text[pos] == '\'') { value += '\''; ++pos; }
                        else { closed = true; break; }
                    }
                    else value += c;
                }
                if (!closed) throw std::runtime_error("Unterminated SQL string");
            }
            else
            {
                const size_t start = pos;
                while (pos < text.size() && text[pos] != ',' && text[pos] != ')') ++pos;
                value = text.substr(start, pos - start);
                while (!value.empty() && space(value.back())) value.pop_back();
                if (value == "NULL") value.clear();
            }
            row.push_back(std::move(value));
            skip_space(text, pos);
            if (pos >= text.size()) throw std::runtime_error("Unterminated SQL row");
            const char separator = text[pos++];
            if (separator == ')') return row;
            if (separator != ',') throw std::runtime_error("Invalid SQL row separator");
        }
    }

    static Tables parse_dump(const std::string& path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file) throw std::runtime_error("Cannot open migration dump: " + path);
        const std::string sql((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        Tables tables;
        size_t pos = 0;
        bool saw_insert = false;
        while (pos < sql.size())
        {
            // Skip mysqldump comments before processing a statement.
            while (pos < sql.size())
            {
                skip_space(sql, pos);
                if (sql.compare(pos, 2, "--") == 0 || sql[pos] == '#')
                {
                    const auto end = sql.find('\n', pos);
                    pos = end == std::string::npos ? sql.size() : end + 1;
                }
                else if (sql.compare(pos, 2, "/*") == 0)
                {
                    const auto end = sql.find("*/", pos + 2);
                    if (end == std::string::npos) throw std::runtime_error("Unterminated SQL comment");
                    pos = end + 2;
                }
                else break;
            }
            if (pos >= sql.size()) break;
            // Scan statement boundaries without treating semicolons in strings as delimiters.
            const size_t start = pos;
            bool quoted = false, escaped = false;
            while (pos < sql.size())
            {
                const char c = sql[pos++];
                if (escaped) { escaped = false; continue; }
                if (quoted && c == '\\') { escaped = true; continue; }
                if (c == '\'')
                {
                    if (quoted && pos < sql.size() && sql[pos] == '\'') { ++pos; continue; }
                    quoted = !quoted;
                }
                if (!quoted && c == ';') break;
            }
            const std::string statement = sql.substr(start, pos - start);
            size_t at = 0;
            skip_space(statement, at);
            // Ignore mysqldump headers, DDL and comments.
            if (statement.compare(at, 6, "INSERT") != 0 &&
                statement.compare(at, 6, "insert") != 0) continue;
            at += 6;
            if (identifier(statement, at) != "INTO" &&
                statement.substr(at - 4, 4) != "into")
                throw std::runtime_error("Invalid INSERT statement");
            const auto table = identifier(statement, at);
            skip_space(statement, at);
            if (at < statement.size() && statement[at] == '(')
                throw std::runtime_error("Column-list INSERTs are not supported; export with --skip-extended-insert and without column names");
            auto keyword = identifier(statement, at);
            if (keyword != "VALUES" && keyword != "values")
                throw std::runtime_error("Expected VALUES in INSERT");
            saw_insert = true;
            while (true)
            {
                skip_space(statement, at);
                tables[table].push_back(parse_row(statement, at));
                skip_space(statement, at);
                if (at < statement.size() && statement[at] == ',') { ++at; continue; }
                if (at >= statement.size() || statement[at] != ';')
                    throw std::runtime_error("Invalid INSERT terminator");
                break;
            }
        }
        if (!saw_insert) throw std::runtime_error("No INSERT statements in migration dump");
        return tables;
    }

    void execute(const char* sql)
    {
        char* error = nullptr;
        if (sqlite3_exec(db_, sql, nullptr, nullptr, &error) != SQLITE_OK)
        {
            std::string message = error ? error : "SQLite failure";
            sqlite3_free(error);
            throw std::runtime_error(message);
        }
    }

    bool insert(const char* sql, const Row& values)
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db_));
        if (sqlite3_bind_parameter_count(stmt) != static_cast<int>(values.size()))
        {
            sqlite3_finalize(stmt);
            throw std::runtime_error("Migration binding count mismatch");
        }
        for (size_t i = 0; i < values.size(); ++i)
            sqlite3_bind_text(stmt, static_cast<int>(i + 1), values[i].c_str(),
                              static_cast<int>(values[i].size()), SQLITE_TRANSIENT);
        const int rc = sqlite3_step(stmt);
        const bool changed = sqlite3_changes(db_) > 0;
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db_));
        return changed;
    }

    static const std::vector<Row>& get(const Tables& tables, const std::string& table)
    {
        static const std::vector<Row> empty;
        const auto it = tables.find(table);
        return it == tables.end() ? empty : it->second;
    }

    static void require(const Row& row, size_t size)
    {
        if (row.size() != size) throw std::runtime_error("Unexpected legacy row width");
    }

    static std::string user(const UserMap& map, const std::string& id)
    {
        auto it = map.find(id);
        if (it == map.end()) throw std::runtime_error("Unknown legacy user: " + id);
        return it->second;
    }

    // Existing accounts are matched by name and left as they are.
    void import_users(const Tables& tables, UserMap& map, Counts& counts)
    {
        for (const auto& r : get(tables, "tf_users"))
        {
            require(r, 11);
            if (r[0].empty() || r[1].empty()) throw std::runtime_error("Invalid legacy user");
            const auto existing = lookup("SELECT id FROM users WHERE username = ?", r[1]);
            map[r[0]] = existing.empty() ? "legacy-user-" + r[0] : existing;
            if (!existing.empty()) continue;
            // Levels: 0 user, 1 administrator, 2 super administrator. The hash of
            // a deactivated account is made unusable so that it stays locked.
            const bool admin = r[6] == "1" || r[6] == "2";
            const bool active = r[10] != "0";
            if (insert("INSERT INTO users(id,username,password_hash,role) VALUES(?,?,?,?)",
                       {map[r[0]], r[1], active ? r[2] : "deactivated:" + r[2], admin ? "Admin" : "User"})) ++counts.users;
        }
    }

    void import_transfers(const Tables& tables, const UserMap& map, Counts& counts)
    {
        const auto& rows = get(tables, "tf_transfers");
        if (rows.empty()) return;
        if (map.empty()) throw std::runtime_error("The dump has transfers but no users");

        // TorrentFlux finds a transfer's owner through its traffic totals, or
        // for older ones through the log entry of its upload.
        std::map<std::string, std::string> owners, names;
        for (const auto& r : get(tables, "tf_users")) names[r[1]] = user(map, r[0]);
        for (const auto& r : get(tables, "tf_log"))
            if (r.size() >= 4 && names.contains(r[1]) && (r[3] == "File Upload" || r[3] == "URL Upload" || r[3] == "Reset Owner"))
                owners[r[2]] = names[r[1]];
        for (const auto& r : get(tables, "tf_transfer_totals"))
            if (r.size() >= 2 && map.contains(r[1])) owners[r[0]] = map.at(r[1]);
        const auto fallback = fallback_owner(tables, map);

        for (const auto& r : rows)
        {
            require(r, 17);
            auto owner = owners.find(r[3]);
            if (r[3].empty() || owner == owners.end()) owner = owners.find(r[0]);
            // The .torrent files are not in the database, but the info hash is
            // enough to find a torrent. Other links were only kept in files.
            const bool torrent = r[1] == "torrent" && r[3].size() == 40 &&
                r[3].find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
            const std::string id = "legacy-" + safe_id(r[0]);
            if (!insert("INSERT OR IGNORE INTO transfers(id,owner_user_id,source,destination,status,error_message) VALUES(?,?,?,?,?,?)",
                        {id, owner == owners.end() ? fallback : owner->second,
                         torrent ? "magnet:?xt=urn:btih:" + r[3] : r[0], r[5],
                         !torrent ? "Failed" : r[6] == "1" ? "Running" : "Paused",
                         torrent ? "" : "The original link is not part of the database dump. Add this transfer again."})) continue;
            ++counts.transfers;
            if (owner == owners.end()) ++counts.unowned_transfers;
            if (!torrent) ++counts.incomplete_transfers;
            insert("INSERT OR IGNORE INTO transfer_settings(transfer_id,max_upload_rate,max_download_rate,max_connections,seed_ratio_limit) VALUES(?,?,?,?,?)",
                   {id, bytes(r[7]), bytes(r[8]), r[15], ratio(r[12])});
        }
    }

    // Administrators can reassign what nobody is recorded as owning.
    static std::string fallback_owner(const Tables& tables, const UserMap& map)
    {
        for (const auto* level : {"2", "1"})
            for (const auto& r : get(tables, "tf_users")) if (r[6] == level) return user(map, r[0]);
        return map.begin()->second;
    }

    // A transfer's name, as an id that is safe in web addresses.
    static std::string safe_id(const std::string& name)
    {
        std::string result;
        for (const unsigned char c : name) result += std::isalnum(c) || c == '-' || c == '_' ? static_cast<char>(c) : '_';
        // Different names must not become the same id.
        std::uint32_t hash = 2166136261u;
        for (const unsigned char c : name) hash = (hash ^ c) * 16777619u;
        return result.substr(0, 80) + "-" + std::to_string(hash);
    }

    // TorrentFlux stores rates in KB/s, and negative ones for "unlimited".
    static std::string bytes(const std::string& kilobytes)
    {
        return std::to_string(std::max(0LL, std::strtoll(kilobytes.c_str(), nullptr, 10)) * 1024);
    }

    // It stores the ratio at which seeding stops as a percentage.
    static std::string ratio(const std::string& percent)
    {
        return std::to_string(std::max(0LL, std::strtoll(percent.c_str(), nullptr, 10)) / 100.0);
    }

    void import_cookies(const Tables& tables, const UserMap& map, Counts& counts)
    {
        for (const auto& r : get(tables, "tf_cookies"))
        {
            require(r, 4);
            // One row holds a whole Cookie header: "name=value; name=value".
            int part = 0;
            for (std::size_t start = 0; start < r[3].size();)
            {
                const auto end = std::min(r[3].find(';', start), r[3].size());
                const auto pair = trim(r[3].substr(start, end - start));
                start = end + 1;
                const auto equals = pair.find('=');
                if (equals == std::string::npos || equals == 0) continue;
                const auto id = "legacy-cookie-" + r[0] + (part == 0 ? "" : "-" + std::to_string(part));
                ++part;
                if (insert("INSERT OR IGNORE INTO user_cookies(id,user_id,name,value,domain) VALUES(?,?,?,?,?)",
                           {id, user(map, r[1]), trim(pair.substr(0, equals)), trim(pair.substr(equals + 1)), r[2]})) ++counts.cookies;
            }
        }
    }

    static std::string trim(const std::string& text)
    {
        const auto first = text.find_first_not_of(" \t");
        return first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(" \t") - first + 1);
    }

    void import_messages(const Tables& tables, const UserMap& map, Counts& counts)
    {
        // Legacy message participants are usernames, not numeric uids.
        std::map<std::string, std::string> names;
        for (const auto& r : get(tables, "tf_users"))
        {
            require(r, 11);
            names[r[1]] = user(map, r[0]);
        }
        for (const auto& r : get(tables, "tf_messages"))
        {
            require(r, 8);
            if (!names.contains(r[1]) || !names.contains(r[2]))
                throw std::runtime_error("Unknown legacy message participant");
            if (insert("INSERT OR IGNORE INTO messages(id,sender_id,recipient_id,body,read,created_at) VALUES(?,?,?,?,?,?)",
                       {"legacy-message-" + r[0], names.at(r[2]), names.at(r[1]),
                        r[3], r[4] == "1" ? "0" : "1", r[6]})) ++counts.messages;
        }
    }

    void import_rss_feeds(const Tables& tables, Counts& counts)
    {
        for (const auto& r : get(tables, "tf_rss"))
        {
            require(r, 2);
            if (insert("INSERT OR IGNORE INTO rss_feeds(url) VALUES(?)", {r[1]})) ++counts.rss_feeds;
        }
    }

    void import_profiles(const Tables& tables, const UserMap& map, Counts& counts)
    {
        for (const auto& r : get(tables, "tf_trprofiles"))
        {
            require(r, 15);
            if (insert("INSERT OR IGNORE INTO transfer_profiles(id,user_id,name,destination,max_upload_rate,max_download_rate,max_connections,seed_ratio_limit) VALUES(?,?,?,?,?,?,?,?)",
                       {"legacy-profile-" + r[0], user(map, r[2]), r[1], r[14], bytes(r[4]), bytes(r[5]), r[12], ratio(r[9])})) ++counts.profiles;
        }
    }

    // Only settings with a counterpart here are imported.
    void import_settings(const Tables& tables, Counts& counts)
    {
        enum class Kind { Number, Rate, Switch, Text };
        struct Mapping { const char* legacy; const char* category; const char* key; Kind kind; };
        static constexpr Mapping mappings[] = {
            {"max_upload_rate", "transfer", "default_max_upload_rate", Kind::Rate},
            {"max_download_rate", "transfer", "default_max_download_rate", Kind::Rate},
            {"maxcons", "transfer", "default_max_connections", Kind::Number},
            {"pagetitle", "webapp", "page_title", Kind::Text},
            {"enable_home_dirs", "directory", "enable_home_dirs", Kind::Switch},
            {"days_to_keep", "activity", "activity_retention_days", Kind::Number},
            {"servermon_update", "server", "monitor_update_interval", Kind::Number},
            {"fluxd_Qmgr_enabled", "control", "queue_enabled", Kind::Switch},
            {"fluxd_Qmgr_maxTotalTransfers", "server", "max_concurrent_transfers", Kind::Number}};
        for (const auto& r : get(tables, "tf_settings"))
        {
            require(r, 2);
            for (const auto& mapping : mappings)
            {
                if (r[0] != mapping.legacy) continue;
                std::string value;
                if (mapping.kind == Kind::Rate) value = bytes(r[1]);
                else if (mapping.kind == Kind::Number) value = std::to_string(std::max(0LL, std::strtoll(r[1].c_str(), nullptr, 10)));
                else if (mapping.kind == Kind::Switch) value = r[1] == "1" ? "true" : "false";
                else
                {
                    // Stored as JSON text
                    value = "\"";
                    for (const char c : r[1])
                    {
                        if (static_cast<unsigned char>(c) < 32) continue;
                        if (c == '"' || c == '\\') value += '\\';
                        value += c;
                    }
                    value += '"';
                }
                if (insert("INSERT OR IGNORE INTO admin_settings(category,key,value) VALUES(?,?,?)",
                           {mapping.category, mapping.key, value})) ++counts.settings;
            }
        }
    }

    void import_totals(const Tables& tables, const UserMap& map, Counts& counts)
    {
        const auto fallback = map.empty() ? "" : fallback_owner(tables, map);
        for (const auto& r : get(tables, "tf_transfer_totals"))
        {
            require(r, 4);
            // User 0 stands for totals that belong to nobody in particular.
            const auto owner = map.contains(r[1]) ? map.at(r[1]) : fallback;
            if (insert("INSERT INTO transfer_stats_history(transfer_id,user_id,snapshot_at,uploaded_bytes,downloaded_bytes) "
                       "SELECT ?1,?2,unixepoch(),?3,?4 WHERE NOT EXISTS "
                       "(SELECT 1 FROM transfer_stats_history WHERE transfer_id=?1 AND user_id=?2)",
                       {r[0], owner, r[2], r[3]})) ++counts.snapshots;
        }
    }

    std::string lookup(const char* sql, const std::string& value)
    {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db_));
        sqlite3_bind_text(stmt, 1, value.c_str(), -1, SQLITE_TRANSIENT);
        std::string result;
        if (sqlite3_step(stmt) == SQLITE_ROW) result = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        sqlite3_finalize(stmt);
        return result;
    }
};

} // namespace tf::application