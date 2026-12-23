#pragma once
#include "sqlite_database.hpp"
#include <optional>
#include <stdexcept>
#include <string>
#include <cstdint>

namespace tf::infrastructure::persistence {

struct FileChecksum {
    std::string name, md5, sha1, sha256;
    std::int64_t size{};
};

class SqliteFileChecksumRepository {
public:
    explicit SqliteFileChecksumRepository(SqliteDatabase& db) : db_(db) {}

    std::optional<FileChecksum> get(const std::string& transfer_id, const std::string& name,
                                    std::int64_t size) const {
        sqlite3_stmt* stmt = nullptr;
        const char* sql = "SELECT md5,sha1,sha256 FROM file_checksums WHERE transfer_id=? AND name=? AND size=?";
        if (sqlite3_prepare_v2(db_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error("Unable to read checksum cache");
        sqlite3_bind_text(stmt, 1, transfer_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, size);
        std::optional<FileChecksum> out;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            out = FileChecksum{name,
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)),
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)), size};
        }
        sqlite3_finalize(stmt);
        return out;
    }

    void put(const std::string& transfer_id, const FileChecksum& value) {
        sqlite3_stmt* stmt = nullptr;
        const char* sql = "INSERT OR REPLACE INTO file_checksums "
                          "(transfer_id,name,size,md5,sha1,sha256) VALUES(?,?,?,?,?,?)";
        if (sqlite3_prepare_v2(db_.handle(), sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error("Unable to prepare checksum cache");
        sqlite3_bind_text(stmt, 1, transfer_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, value.name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, value.size);
        sqlite3_bind_text(stmt, 4, value.md5.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, value.sha1.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 6, value.sha256.c_str(), -1, SQLITE_TRANSIENT);
        const int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) throw std::runtime_error("Unable to save checksum cache");
    }
private:
    SqliteDatabase& db_;
};
} // namespace tf::infrastructure::persistence
