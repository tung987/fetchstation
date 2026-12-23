#pragma once

#include <chrono>
#include <string>

namespace tf::domain
{

struct Session
{
    std::string id;
    std::string user_id;
    std::chrono::system_clock::time_point created_at{};
    std::chrono::system_clock::time_point expires_at{};
};

} // namespace tf::domain