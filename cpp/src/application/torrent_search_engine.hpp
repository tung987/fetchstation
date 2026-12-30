#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace tf::application
{

struct SearchResult
{
    std::string name;
    std::string magnet_or_download_url;
    int64_t size{0};  // 0 if the site does not tell
    int seeds{0};     // -1 if the site does not tell
    int peers{0};
    std::string engine_name;
};

// A failed search whose reason may be shown to users.
struct SearchProblem : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

class TorrentSearchEngine
{
public:
    virtual ~TorrentSearchEngine() = default;
    virtual std::vector<SearchResult> search(const std::string& query) = 0;
    virtual std::string name() const = 0;
    // False while something that it needs, such as an API key, is not set.
    virtual bool ready() const { return true; }
};

} // namespace tf::application