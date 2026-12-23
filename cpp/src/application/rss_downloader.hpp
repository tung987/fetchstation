#pragma once

#include "../domain/transfer.hpp"
#include "queue_manager.hpp"

#include <string>
#include <vector>

namespace tf::application
{

// RSS auto-downloader for automatic feed ingestion
class RssDownloader
{
public:
    virtual ~RssDownloader() = default;

    // Add RSS feed URL to monitor
    virtual void add_feed(const std::string& url) = 0;

    // Remove RSS feed from monitoring
    virtual void remove_feed(const std::string& url) = 0;

    // Scan RSS feeds for new entries
    virtual void scan_new_entries() = 0;

    // Get list of monitored feeds
    virtual std::vector<std::string> get_monitored_feeds() = 0;
};

} // namespace tf::application