#pragma once

#include "../domain/transfer_profile.hpp"
#include <optional>
#include <vector>

namespace tf::application
{

class TransferProfileRepository
{
public:
    virtual ~TransferProfileRepository() = default;
    virtual bool create(const tf::domain::TransferProfile& profile) = 0;
    virtual std::optional<tf::domain::TransferProfile> find_by_id(const std::string& id) = 0;
    virtual std::vector<tf::domain::TransferProfile> list_by_user(const std::string& user_id) = 0;
    virtual bool update(const tf::domain::TransferProfile& profile) = 0;
    virtual bool remove(const std::string& id, const std::string& user_id) = 0;
};

} // namespace tf::application