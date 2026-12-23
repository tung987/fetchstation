#pragma once

#include <cstdint>
#include <string>

namespace tf::domain
{

struct RssFeedItem
{
    std::string id;
    std::string feed_url;
    std::string title;
    std::string link;
    std::string description;
    std::string enclosure_url;
    int64_t enclosure_size{0};
    int64_t published_at{0};
};

} // namespace tf::domain