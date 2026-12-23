#pragma once

#include "../../application/message_repository.hpp"
#include "sqlite_database.hpp"

#include <sqlite3.h>
#include <stdexcept>
#include <utility>

namespace tf::infrastructure::persistence
{

class SqliteMessageRepository final : public tf::application::MessageRepository
{
public:
    explicit SqliteMessageRepository(SqliteDatabase& database)
        : database_(database)
    {
    }

    void save(const tf::domain::Message& message) override
    {
        auto* statement = prepare(
            "INSERT INTO messages (id, sender_id, recipient_id, subject, body, read, created_at) "
            "VALUES (?, ?, ?, ?, ?, ?, ?) "
            "ON CONFLICT(id) DO UPDATE SET sender_id=excluded.sender_id, "
            "recipient_id=excluded.recipient_id, subject=excluded.subject, "
            "body=excluded.body, read=excluded.read, created_at=excluded.created_at");
        bind_text(statement, 1, message.id);
        bind_text(statement, 2, message.sender_id);
        bind_text(statement, 3, message.recipient_id);
        bind_text(statement, 4, message.subject);
        bind_text(statement, 5, message.body);
        sqlite3_bind_int(statement, 6, message.read ? 1 : 0);
        sqlite3_bind_int64(statement, 7, message.created_at);
        const int result = sqlite3_step(statement);
        sqlite3_finalize(statement);
        if (result != SQLITE_DONE)
            throw std::runtime_error("Failed to save message");
    }

    std::optional<tf::domain::Message> find_by_id(const std::string& id) override
    {
        auto* statement = prepare(
            "SELECT id, sender_id, recipient_id, subject, body, read, created_at "
            "FROM messages WHERE id = ?");
        bind_text(statement, 1, id);
        std::optional<tf::domain::Message> result;
        if (sqlite3_step(statement) == SQLITE_ROW)
            result = read_message(statement);
        sqlite3_finalize(statement);
        return result;
    }

    std::vector<tf::domain::Message> list_inbox(const std::string& user_id) override
    {
        return list_for("recipient_id", user_id);
    }

    std::vector<tf::domain::Message> list_outbox(const std::string& user_id) override
    {
        return list_for("sender_id", user_id);
    }

    bool mark_read(const std::string& id) override
    {
        auto* statement = prepare("UPDATE messages SET read = 1 WHERE id = ?");
        bind_text(statement, 1, id);
        const bool success = sqlite3_step(statement) == SQLITE_DONE
                             && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(statement);
        return success;
    }

    bool delete_message(const std::string& id) override
    {
        auto* statement = prepare("DELETE FROM messages WHERE id = ?");
        bind_text(statement, 1, id);
        const bool success = sqlite3_step(statement) == SQLITE_DONE
                             && sqlite3_changes(database_.handle()) > 0;
        sqlite3_finalize(statement);
        return success;
    }

    std::size_t unread_count(const std::string& user_id) override
    {
        auto* statement = prepare(
            "SELECT COUNT(*) FROM messages WHERE recipient_id = ? AND read = 0");
        bind_text(statement, 1, user_id);
        std::size_t count = 0;
        if (sqlite3_step(statement) == SQLITE_ROW)
            count = static_cast<std::size_t>(sqlite3_column_int64(statement, 0));
        sqlite3_finalize(statement);
        return count;
    }

private:
    sqlite3_stmt* prepare(const char* sql)
    {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr) != SQLITE_OK)
            throw std::runtime_error("Failed to prepare message query");
        return statement;
    }

    static void bind_text(sqlite3_stmt* statement, int index, const std::string& value)
    {
        sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT);
    }

    static tf::domain::Message read_message(sqlite3_stmt* statement)
    {
        tf::domain::Message message;
        message.id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        message.sender_id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
        message.recipient_id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
        message.subject = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));
        message.body = reinterpret_cast<const char*>(sqlite3_column_text(statement, 4));
        message.read = sqlite3_column_int(statement, 5) != 0;
        message.created_at = sqlite3_column_int64(statement, 6);
        return message;
    }

    std::vector<tf::domain::Message> list_for(const char* column, const std::string& user_id)
    {
        const std::string sql =
            std::string("SELECT id, sender_id, recipient_id, subject, body, read, created_at "
                        "FROM messages WHERE ") + column + " = ? ORDER BY created_at DESC, id DESC";
        auto* statement = prepare(sql.c_str());
        bind_text(statement, 1, user_id);
        std::vector<tf::domain::Message> messages;
        while (sqlite3_step(statement) == SQLITE_ROW)
            messages.push_back(read_message(statement));
        sqlite3_finalize(statement);
        return messages;
    }

    SqliteDatabase& database_;
};

} // namespace tf::infrastructure::persistence