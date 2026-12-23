#pragma once

#include "../domain/transfer.hpp"

#include <optional>
#include <string>
#include <vector>

namespace tf::application
{

class TransferRepository
{
public:
    virtual ~TransferRepository() = default;

    virtual void save(const tf::domain::Transfer& transfer) = 0;
    virtual void delete_transfer(const std::string& id) = 0;
    virtual std::optional<tf::domain::Transfer> find_by_id(const std::string& id) = 0;
    virtual std::vector<tf::domain::Transfer> list() = 0;
    virtual bool reorder(const std::string& id, const std::string& after_id,
                         const std::string& owner_user_id) = 0;
    virtual void update_status(
        const std::string& id,
        tf::domain::TransferStatus status) = 0;
};

} // namespace tf::application