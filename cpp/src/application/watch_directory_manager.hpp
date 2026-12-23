#pragma once

#include "../domain/transfer.hpp"
#include "queue_manager.hpp"

#include <string>
#include <vector>

namespace tf::application
{

// Watch directory manager for automatic file ingestion
class WatchDirectoryManager
{
public:
    virtual ~WatchDirectoryManager() = default;

    // Add watch directory to monitor
    virtual void add_watch_directory(const std::string& path) = 0;

    // Remove watch directory from monitoring
    virtual void remove_watch_directory(const std::string& path) = 0;

    // Scan watch directories for new files
    virtual void scan_new_files() = 0;

    // Get list of monitored directories
    virtual std::vector<std::string> get_monitored_directories() = 0;
};

} // namespace tf::application