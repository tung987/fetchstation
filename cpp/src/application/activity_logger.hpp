#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tf::application
{

struct ActivityEntry
{
    std::int64_t id{};
    std::string user_id;
    std::string action;
    std::string detail;
    std::string ip_address;
    std::int64_t created_at{};
};

struct ActivityFilter
{
    std::string user_id;
    std::string action;
    std::int64_t start{};
    std::int64_t end{};
    int page{1};
    int limit{50};
};

class ActivityLogger
{
public:
    virtual ~ActivityLogger() = default;

    virtual void log(const std::string& user_id,
                     const std::string& action,
                     const std::string& detail = "",
                     const std::string& ip = "") = 0;

    virtual std::vector<ActivityEntry> list(const ActivityFilter& filter) = 0;

    virtual int prune(int retention_days) = 0;
};

} // namespace tf::application