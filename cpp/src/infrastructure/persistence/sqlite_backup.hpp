#pragma once
#include "schema_manager.hpp"
#include "sqlite_database.hpp"
#include <filesystem>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <algorithm>

namespace tf::infrastructure::persistence
{
class SqliteBackup
{
public:
    struct Entry { std::string filename; std::uintmax_t size; };
    SqliteBackup(SqliteDatabase& database, std::filesystem::path directory)
        : database_(database), directory_(std::move(directory)) {}

    static bool valid_filename(const std::string& name)
    {
        if (name.size() < 11 || name.substr(0, 7) != "backup_" ||
            name.substr(name.size()-3) != ".db") return false;
        for (size_t i = 7; i < name.size()-3; ++i)
            if ((name[i] < '0' || name[i] > '9') && name[i] != '_') return false;
        return true;
    }

    std::filesystem::path checked_path(const std::string& name) const
    {
        if (!valid_filename(name)) throw std::invalid_argument("Invalid backup filename");
        auto path = directory_ / name;
        std::error_code ec;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec)))
            throw std::invalid_argument("Symbolic links are not allowed");
        return path;
    }

    // Automatic backups have a fourth number in their name.
    static bool is_automatic(const std::string& name)
    {
        return valid_filename(name) && std::count(name.begin(), name.end(), '_') == 4 && name.ends_with("_1.db");
    }

    // Makes a backup if the last automatic one is older than the interval, and
    // then deletes the oldest automatic ones. Those made by hand are kept.
    bool create_if_due(std::chrono::seconds interval, std::size_t keep)
    {
        std::vector<std::string> automatic;  // Newest first
        for (const auto& entry : list()) if (is_automatic(entry.filename)) automatic.push_back(entry.filename);
        const auto now = std::chrono::system_clock::now();
        if (!automatic.empty() && now - time_of(automatic.front()) < interval) return false;
        automatic.insert(automatic.begin(), create(true));
        for (std::size_t i = std::max<std::size_t>(keep, 1); i < automatic.size(); ++i)
            std::filesystem::remove(checked_path(automatic[i]));
        return true;
    }

    std::string create(bool automatic = false)
    {
        std::filesystem::create_directories(directory_);
        auto now = std::chrono::system_clock::now();
        auto timestamp = std::chrono::system_clock::to_time_t(now);
        std::tm tm{};
        gmtime_r(&timestamp, &tm);
        std::ostringstream text;
        text << "backup_" << std::put_time(&tm, "%Y%m%d_%H%M%S") << "_"
             << std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count() % 1000000 << (automatic ? "_1.db" : ".db");
        auto name = text.str();
        auto path = checked_path(name);
        try { copy(database_.handle(), path); }
        catch (...) { std::filesystem::remove(path); throw; }
        return name;
    }

    std::vector<Entry> list() const
    {
        std::vector<Entry> files;
        std::error_code ec;
        std::filesystem::directory_iterator it(directory_, ec);
        if (ec) return files;
        for (const auto& file : it)
        {
            auto name = file.path().filename().string();
            if (valid_filename(name) && !file.is_symlink(ec) && file.is_regular_file(ec))
                files.push_back({name, file.file_size(ec)});
            ec.clear();
        }
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
            return a.filename > b.filename;
        });
        return files;
    }

    void restore(const std::string& name)
    {
        auto path = checked_path(name);
        if (!std::filesystem::is_regular_file(path))
            throw std::invalid_argument("Backup not found");
        sqlite3* source = nullptr;
        if (sqlite3_open_v2(path.c_str(), &source, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK)
        {
            if (source) sqlite3_close(source);
            throw std::runtime_error("Unable to open backup");
        }
        try
        {
            // Preserve current database before overwriting its live connection.
            create();
            transfer(source, database_.handle());
            // The backup may come from an older version.
            SchemaManager::initialize(database_);
        }
        catch (...) { sqlite3_close(source); throw; }
        sqlite3_close(source);
    }

    std::filesystem::path download_path(const std::string& name) const
    {
        auto path = checked_path(name);
        if (!std::filesystem::is_regular_file(path))
            throw std::invalid_argument("Backup not found");
        return path;
    }

private:
    SqliteDatabase& database_;
    std::filesystem::path directory_;

    static std::chrono::system_clock::time_point time_of(const std::string& name)
    {
        std::tm tm{};
        std::istringstream(name.substr(7, 15)) >> std::get_time(&tm, "%Y%m%d_%H%M%S");
        return std::chrono::system_clock::from_time_t(::timegm(&tm));
    }

    static void transfer(sqlite3* source, sqlite3* destination)
    {
        auto* backup = sqlite3_backup_init(destination, "main", source, "main");
        if (!backup) throw std::runtime_error("Could not initialize SQLite backup");
        auto result = sqlite3_backup_step(backup, -1);
        auto finish = sqlite3_backup_finish(backup);
        if (result != SQLITE_DONE || finish != SQLITE_OK)
            throw std::runtime_error("SQLite backup operation failed");
    }

    static void copy(sqlite3* source, const std::filesystem::path& path)
    {
        sqlite3* dest = nullptr;
        if (sqlite3_open_v2(path.c_str(), &dest, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_EXCLUSIVE, nullptr) != SQLITE_OK)
        {
            if (dest) sqlite3_close(dest);
            throw std::runtime_error("Could not create backup file");
        }
        try { transfer(source, dest); }
        catch (...) { sqlite3_close(dest); throw; }
        sqlite3_close(dest);
    }
};
} // namespace tf::infrastructure::persistence
