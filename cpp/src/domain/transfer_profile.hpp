#pragma once

#include <cstdint>
#include <string>

namespace tf::domain
{

struct TransferProfile
{
    std::string id;
    std::string user_id;
    std::string name;
    std::string destination;
    int max_upload_rate = 0;
    int max_download_rate = 0;
    int max_connections = 50;
    double seed_ratio_limit = 0;
    std::int64_t created_at = 0;
};

} // namespace tf::domain