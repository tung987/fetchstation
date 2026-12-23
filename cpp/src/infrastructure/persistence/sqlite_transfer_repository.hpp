#pragma once

#include "../../application/transfer_repository.hpp"
#include "sqlite_database.hpp"

#include <chrono>
#include <algorithm>
#include <numeric>
#include <vector>

namespace tf::infrastructure::persistence
{

class SqliteTransferRepository final : public tf::application::TransferRepository
{
public:
    explicit SqliteTransferRepository(SqliteDatabase& database)
        : database_(database)
    {
    }

    void save(const tf::domain::Transfer& transfer) override
    {
        constexpr const char* sql =
            "INSERT OR REPLACE INTO transfers "
            "(id, owner_user_id, source, destination, status, created_at, completed_at, total_bytes, error_message, sort_order, output_path) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);

        sqlite3_bind_text(statement, 1, transfer.id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 2, transfer.owner_user_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 3, transfer.source.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(statement, 4, transfer.destination.c_str(), -1, SQLITE_TRANSIENT);

        const char* status = "Queued";
        if (transfer.status == tf::domain::TransferStatus::Running) status = "Running";
        else if (transfer.status == tf::domain::TransferStatus::Paused) status = "Paused";
        else if (transfer.status == tf::domain::TransferStatus::Completed) status = "Completed";
        else if (transfer.status == tf::domain::TransferStatus::Failed) status = "Failed";

        sqlite3_bind_text(statement, 5, status, -1, SQLITE_TRANSIENT);

        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            transfer.created_at.time_since_epoch()).count();
        sqlite3_bind_int64(statement, 6, static_cast<sqlite3_int64>(ms));
        sqlite3_bind_int64(statement, 7, std::chrono::duration_cast<std::chrono::milliseconds>(transfer.completed_at.time_since_epoch()).count());
        sqlite3_bind_int64(statement, 8, transfer.total_bytes);
        sqlite3_bind_text(statement, 9, transfer.error_message.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(statement, 10, transfer.sort_order);
        sqlite3_bind_text(statement, 11, transfer.output_path.c_str(), -1, SQLITE_TRANSIENT);

        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

    void delete_transfer(const std::string& id) override
    {
        constexpr const char* sql = "DELETE FROM transfers WHERE id = ?;";
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr) != SQLITE_OK)
            return;
        sqlite3_bind_text(statement, 1, id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(statement);
        sqlite3_finalize(statement);
    }

    std::optional<tf::domain::Transfer> find_by_id(const std::string& id) override
    {
        constexpr const char* sql =
            "SELECT id, owner_user_id, source, destination, status, created_at, completed_at, total_bytes, error_message, sort_order, output_path "
            "FROM transfers WHERE id = ?;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);
        sqlite3_bind_text(statement, 1, id.c_str(), -1, SQLITE_TRANSIENT);

        if (sqlite3_step(statement) != SQLITE_ROW)
        {
            sqlite3_finalize(statement);
            return std::nullopt;
        }

        tf::domain::Transfer transfer;
        transfer.id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        transfer.owner_user_id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
        transfer.source = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
        transfer.destination = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));

        const auto* status = reinterpret_cast<const char*>(sqlite3_column_text(statement, 4));
        if (status != nullptr && std::string(status) == "Running") transfer.status = tf::domain::TransferStatus::Running;
        else if (status != nullptr && std::string(status) == "Paused") transfer.status = tf::domain::TransferStatus::Paused;
        else if (status != nullptr && std::string(status) == "Completed") transfer.status = tf::domain::TransferStatus::Completed;
        else if (status != nullptr && std::string(status) == "Failed") transfer.status = tf::domain::TransferStatus::Failed;
        else transfer.status = tf::domain::TransferStatus::Queued;

        auto created_ms = sqlite3_column_int64(statement, 5);
        transfer.created_at = std::chrono::system_clock::time_point{
            std::chrono::milliseconds(created_ms)};

        transfer.completed_at = std::chrono::system_clock::time_point{std::chrono::milliseconds(sqlite3_column_int64(statement, 6))};
        transfer.total_bytes = sqlite3_column_int64(statement, 7);
        if (const auto* error = sqlite3_column_text(statement, 8)) transfer.error_message = reinterpret_cast<const char*>(error);
        transfer.sort_order = sqlite3_column_int(statement, 9);
        if (const auto* output = sqlite3_column_text(statement, 10)) transfer.output_path = reinterpret_cast<const char*>(output);
        sqlite3_finalize(statement);
        return transfer;
    }

    std::vector<tf::domain::Transfer> list() override
    {
        std::vector<tf::domain::Transfer> transfers;

        constexpr const char* sql =
            "SELECT id, owner_user_id, source, destination, status, created_at, completed_at, total_bytes, error_message, sort_order, output_path FROM transfers ORDER BY sort_order ASC, created_at DESC, id ASC;";

        sqlite3_stmt* statement = nullptr;
        sqlite3_prepare_v2(database_.handle(), sql, -1, &statement, nullptr);

        while (sqlite3_step(statement) == SQLITE_ROW)
        {
            tf::domain::Transfer transfer;
            transfer.id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
            transfer.owner_user_id = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
            transfer.source = reinterpret_cast<const char*>(sqlite3_column_text(statement, 2));
            transfer.destination = reinterpret_cast<const char*>(sqlite3_column_text(statement, 3));

            const auto* status = reinterpret_cast<const char*>(sqlite3_column_text(statement, 4));
            if (status != nullptr && std::string(status) == "Running") transfer.status = tf::domain::TransferStatus::Running;
            else if (status != nullptr && std::string(status) == "Paused") transfer.status = tf::domain::TransferStatus::Paused;
            else if (status != nullptr && std::string(status) == "Completed") transfer.status = tf::domain::TransferStatus::Completed;
            else if (status != nullptr && std::string(status) == "Failed") transfer.status = tf::domain::TransferStatus::Failed;
            else transfer.status = tf::domain::TransferStatus::Queued;

            auto created_ms = sqlite3_column_int64(statement, 5);
            transfer.created_at = std::chrono::system_clock::time_point{
                std::chrono::milliseconds(created_ms)};

            transfer.completed_at = std::chrono::system_clock::time_point{std::chrono::milliseconds(sqlite3_column_int64(statement, 6))};
            transfer.total_bytes = sqlite3_column_int64(statement, 7);
            if (const auto* error = sqlite3_column_text(statement, 8)) transfer.error_message = reinterpret_cast<const char*>(error);
            transfer.sort_order = sqlite3_column_int(statement, 9);
            if (const auto* output = sqlite3_column_text(statement, 10)) transfer.output_path = reinterpret_cast<const char*>(output);
            transfers.push_back(std::move(transfer));
        }

        sqlite3_finalize(statement);
        return transfers;
    }

    bool reorder(const std::string& id, const std::string& after_id,
                 const std::string& owner_user_id) override
    {
        if (id == after_id) return false;
        DatabaseLock lock(database_);
        if (sqlite3_exec(database_.handle(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK)
            return false;

        auto transfers = list();
        std::vector<tf::domain::Transfer> owned;
        for (const auto& transfer : transfers)
            if (transfer.owner_user_id == owner_user_id) owned.push_back(transfer);

        auto moving = std::find_if(owned.begin(), owned.end(),
            [&](const auto& transfer) { return transfer.id == id; });
        auto anchor = std::find_if(owned.begin(), owned.end(),
            [&](const auto& transfer) { return transfer.id == after_id; });
        if (moving == owned.end() || (!after_id.empty() && anchor == owned.end()))
        {
            sqlite3_exec(database_.handle(), "ROLLBACK", nullptr, nullptr, nullptr);
            return false;
        }

        auto item = *moving;
        owned.erase(moving);
        auto position = after_id.empty() ? owned.begin() :
            std::next(std::find_if(owned.begin(), owned.end(),
                [&](const auto& transfer) { return transfer.id == after_id; }));
        owned.insert(position, item);

        sqlite3_stmt* statement = nullptr;
        bool ok = sqlite3_prepare_v2(database_.handle(),
            "UPDATE transfers SET sort_order = ? WHERE id = ? AND owner_user_id = ?",
            -1, &statement, nullptr) == SQLITE_OK;
        for (size_t i = 0; ok && i < owned.size(); ++i)
        {
            sqlite3_reset(statement);
            sqlite3_clear_bindings(statement);
            sqlite3_bind_int(statement, 1, static_cast<int>(i));
            sqlite3_bind_text(statement, 2, owned[i].id.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(statement, 3, owner_user_id.c_str(), -1, SQLITE_TRANSIENT);
            ok = sqlite3_step(statement) == SQLITE_DONE && sqlite3_changes(database_.handle()) == 1;
        }
        sqlite3_finalize(statement);
        if (sqlite3_exec(database_.handle(), ok ? "COMMIT" : "ROLLBACK",
                         nullptr, nullptr, nullptr) != SQLITE_OK) return false;
        return ok;
    }

    void update_status(const std::string& id, tf::domain::TransferStatus status) override
    {
        DatabaseLock lock(database_);
        auto transfer = find_by_id(id);
        if (!transfer.has_value())
        {
            return;
        }

        if (transfer->status != status &&
            (status == tf::domain::TransferStatus::Completed || status == tf::domain::TransferStatus::Failed))
            transfer->completed_at = std::chrono::system_clock::now();
        transfer->status = status;
        save(*transfer);
    }

private:
    SqliteDatabase& database_;
};

} // namespace tf::infrastructure::persistence