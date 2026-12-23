#pragma once

#include <cstdint>
#include <string>

namespace tf::domain
{

struct UserCookie
{
    std::string id;
    std::string user_id;
    std::string name;
    std::string value;
    std::string domain;
    std::int64_t created_at{0};
};

} // namespace tf::domain