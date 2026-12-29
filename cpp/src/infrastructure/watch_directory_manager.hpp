#pragma once

#include "../application/watch_directory_manager.hpp"

#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace tf::infrastructure
{

// Adds .torrent and .nzb files that appear in the watched directories. Each file is
// copied to the upload directory and the original renamed to "*.added", so it
// is picked up exactly once, even across restarts.
class WatchDirectoryManager final : public tf::application::WatchDirectoryManager
{
public:
    // Creates a transfer for a source; false if it could not.
    using Ingest = std::function<bool(const std::string& source)>;
    using Changed = std::function<void(const std::vector<std::string>& directories)>;

    WatchDirectoryManager(Ingest ingest, std::filesystem::path upload_directory, Changed changed = {})
        : ingest_(std::move(ingest)), upload_directory_(std::move(upload_directory)), changed_(std::move(changed)) {}

    void add_watch_directory(const std::string& path) override
    {
        std::vector<std::string> directories;
        {
            std::lock_guard lock(mutex_);
            directories_.insert(path);
            directories.assign(directories_.begin(), directories_.end());
        }
        if (changed_) changed_(directories);
    }

    void remove_watch_directory(const std::string& path) override
    {
        std::vector<std::string> directories;
        {
            std::lock_guard lock(mutex_);
            directories_.erase(path);
            directories.assign(directories_.begin(), directories_.end());
        }
        if (changed_) changed_(directories);
    }

    // Replace the whole list, without reporting it as a change.
    void set_directories(const std::vector<std::string>& directories)
    {
        std::lock_guard lock(mutex_);
        directories_ = {directories.begin(), directories.end()};
    }

    void scan_new_files() override
    {
        std::lock_guard scanning(scan_mutex_);
        for (const auto& directory : get_monitored_directories()) scan(directory);
    }

    std::vector<std::string> get_monitored_directories() override
    {
        std::lock_guard lock(mutex_);
        return {directories_.begin(), directories_.end()};
    }

private:
    void scan(const std::filesystem::path& directory)
    {
        namespace fs = std::filesystem;
        std::error_code error;
        std::vector<fs::path> found;
        for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
        {
            std::error_code ignored;
            if ((it->path().extension() != ".torrent" && it->path().extension() != ".nzb") || !it->is_regular_file(ignored)) continue;
            // It may still be being copied into place.
            const auto modified = it->last_write_time(ignored);
            if (ignored || fs::file_time_type::clock::now() - modified < std::chrono::seconds(3)) continue;
            found.push_back(it->path());
        }
        for (const auto& path : found) add(path);
    }

    void add(const std::filesystem::path& path)
    {
        namespace fs = std::filesystem;
        std::error_code error;
        fs::create_directories(upload_directory_, error);
        const auto copy = upload_directory_ / (path.extension() == ".nzb" ? "nzb-" + random_text() + "-" + safe_filename(path.filename().string())
                                                                          : "watch-" + random_text() + ".torrent");
        fs::copy_file(path, copy, error);
        const auto renamed = fs::path(path.string() + ".added");
        if (!error) fs::rename(path, renamed, error);
        if (error)
        {
            std::error_code ignored;
            fs::remove(copy, ignored);
            // Report once, not on every scan.
            if (failed_.insert(path.string()).second)
                std::cerr << "Watch directory: cannot take " << path.string() << ": " << error.message() << '\n';
            return;
        }
        if (ingest_(copy.string())) return;
        std::cerr << "Watch directory: cannot add " << path.string() << '\n';
        fs::remove(copy, error);
        fs::rename(renamed, path, error);
    }

    static std::string random_text()
    {
        std::random_device device;
        constexpr char hex[] = "0123456789abcdef";
        std::string result;
        for (int i = 0; i < 16; ++i) result += hex[device() & 15];
        return result;
    }

    Ingest ingest_;
    std::filesystem::path upload_directory_;
    Changed changed_;
    std::mutex mutex_;  // Guards directories_
    std::mutex scan_mutex_;
    std::set<std::string> directories_;
    std::set<std::string> failed_;
};

} // namespace tf::infrastructure
