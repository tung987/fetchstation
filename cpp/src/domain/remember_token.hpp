#pragma once

#include <chrono>
#include <string>

namespace tf::domain
{
struct RememberToken
{
    std::string token;
    std::string user_id;
    std::chrono::system_clock::time_point created_at;
    std::chrono::system_clock::time_point expires_at;
};
}
