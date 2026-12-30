#pragma once

#include "transfer_engine.hpp"

#include <string>
#include <optional>
#include <vector>
#include <cstdint>

namespace tf::application
{

struct TorrentFileEntry
{
    std::string name;
    std::int64_t size{0};
    double progress{0.0};
    int priority{0};
};

struct TorrentPeer
{
    std::string ip;
    std::string client;
    int download_rate{0};
    int upload_rate{0};
    double progress{0};
    std::string flags;
};

struct TorrentScrape
{
    int complete{0};
    int downloaded{0};
    int incomplete{0};
    std::string tracker_url;
};

class BitTorrentEngine : public TransferEngine
{
public:
    virtual std::vector<TorrentFileEntry> files(const std::string&) { return {}; }
    virtual bool set_file_priority(const std::string&, int, int) { return false; }
    virtual std::vector<TorrentPeer> hosts(const std::string&) { return {}; }
    virtual TorrentScrape scrape(const std::string&) { return {}; }

    // The same for every link to and file of one torrent. Empty while it is unknown,
    // such as for a web link that was not fetched yet.
    virtual std::string torrent_id(const tf::domain::Transfer&) { return {}; }

    // A completed torrent keeps its session entry while it is seeding.
    virtual bool seeding(const std::string&) { return false; }
    virtual void stop_seeding(const std::string&) {}
    // Whether a completed torrent was still seeding when the server stopped.
    virtual bool should_resume_seeding(const std::string&) { return false; }

    // Let go of a finished torrent, since its files are about to move. Its saved state stays.
    virtual void release(const std::string&) {}

    // Delete the files that belong to this torrent, and nothing else.
    virtual bool remove_data(const tf::domain::Transfer&) { return false; }
};

} // namespace tf::application
