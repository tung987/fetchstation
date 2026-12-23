#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tf::application
{

struct SearchResult
{
    std::string name;
    std::string magnet_or_download_url;
    int64_t size{0};
    int seeds{0};
    int peers{0};
    std::string engine_name;
};

class TorrentSearchEngine
{
public:
    virtual ~TorrentSearchEngine() = default;
    virtual std::vector<SearchResult> search(const std::string& query) = 0;
    virtual std::string name() const = 0;
};

} // namespace tf::application