#pragma once

#include <string>

namespace tf::domain
{

struct UserSettings
{
    std::string user_id;
    bool auto_download_enabled{false};
    int max_bandwidth_kb_per_sec{0};
    std::string download_directory;
    std::string upload_directory;
    bool encryption_enabled{false};
    int rows_per_page{25};
    std::string date_format{"relative"};
    std::string hidden_columns;
    std::string theme{"dark"};
    std::string language{"en"};
};

} // namespace tf::domain