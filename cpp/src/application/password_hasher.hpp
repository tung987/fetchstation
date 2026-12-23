#pragma once

#include <string>
#include <string_view>

namespace tf::application
{

class PasswordHasher
{
public:
    virtual ~PasswordHasher() = default;

    virtual std::string hash(std::string_view password) = 0;
    virtual bool verify(std::string_view password, const std::string& hash) = 0;

    // Whether a hash is of an older kind that should be replaced when the
    // password is next known.
    virtual bool needs_rehash(const std::string&) { return false; }
};

} // namespace tf::application