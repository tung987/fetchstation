#pragma once

#include "../application/rss_downloader.hpp"
#include "../application/rss_filter.hpp"
#include "http_client.hpp"
#include "persistence/sqlite_rss_repository.hpp"
#include "rss_feed_parser.hpp"

#include <atomic>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

namespace tf::infrastructure
{

// Keeps the stored feeds up to date. When automatic download is on, entries
// that appear after a feed was first read become transfers; the entries present
// at first are only listed, so adding a feed does not download its whole history.
class RssDownloader final : public tf::application::RssDownloader
{
public:
    using Ingest = std::function<bool(const std::string& source)>;

    explicit RssDownloader(persistence::SqliteRssRepository& repository, Ingest ingest = {})
        : repository_(repository), ingest_(std::move(ingest)) {}

    void set_auto_download(bool enabled) { auto_download_ = enabled; }

    // Applies to items that appear from now on.
    void set_filter(tf::application::RssFilter filter)
    {
        std::lock_guard lock(filter_mutex_);
        filter_ = std::move(filter);
    }

    // Make running and future scans give up promptly.
    void stop() { stop_ = true; }

    // Store a feed without reading it yet.
    void register_feed(const std::string& url) { repository_.add_feed(url); }

    void add_feed(const std::string& url) override
    {
        repository_.add_feed(url);
        refresh(url);
    }

    void remove_feed(const std::string& url) override { repository_.remove_feed(url); }

    void scan_new_entries() override
    {
        for (const auto& feed : repository_.feeds())
            if (!stop_) scan(feed);
    }

    std::vector<std::string> get_monitored_feeds() override
    {
        std::vector<std::string> urls;
        for (const auto& feed : repository_.feeds()) urls.push_back(feed.url);
        return urls;
    }

    // False if the feed is unknown or could not be read.
    bool refresh(const std::string& url)
    {
        for (const auto& feed : repository_.feeds())
            if (feed.url == url) return scan(feed);
        return false;
    }

private:
    bool scan(const persistence::SqliteRssRepository::Feed& feed)
    {
        // One scan at a time, so that no entry is seen as new twice.
        std::lock_guard lock(scan_mutex_);
        try
        {
            HttpRequest request;
            request.url = feed.url;
            const auto items = RssFeedParser::parse(HttpClient::fetch(request, stop_, 16 * 1024 * 1024, 15), feed.url);
            const bool first_read = feed.last_poll_at == 0;
            for (const auto& item : items)
            {
                const bool known = repository_.contains(feed.url, item.link);
                repository_.upsert(item);
                if (known || first_read || !auto_download_ || !ingest_) continue;
                {
                    std::lock_guard filter_lock(filter_mutex_);
                    if (!filter_.wants(item.title, feed.url)) continue;
                }
                const auto& source = item.enclosure_url.empty() ? item.link : item.enclosure_url;
                if (tf::application::is_remote_source(source)) ingest_(source);
            }
            repository_.mark_polled(feed.url);
            return true;
        }
        catch (const std::exception& error)
        {
            if (!stop_) std::cerr << "RSS: cannot read " << feed.url << ": " << error.what() << '\n';
            return false;
        }
    }

    persistence::SqliteRssRepository& repository_;
    Ingest ingest_;
    std::atomic<bool> auto_download_{false};
    std::atomic<bool> stop_{false};
    std::mutex scan_mutex_, filter_mutex_;
    tf::application::RssFilter filter_;
};

} // namespace tf::infrastructure
