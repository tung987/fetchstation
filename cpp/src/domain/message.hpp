#pragma once

#include <cstdint>
#include <string>

namespace tf::domain
{

struct Message
{
    std::string id;
    std::string sender_id;
    std::string recipient_id;
    std::string subject;
    std::string body;
    bool read{false};
    std::int64_t created_at{0};
};

} // namespace tf::domain