#pragma once

#include "../domain/transfer.hpp"

#include <optional>
#include <string>
#include <vector>

namespace tf::application
{

class TransferManager
{
public:
    virtual ~TransferManager() = default;

    virtual void enqueue(const tf::domain::Transfer& transfer) = 0;
    virtual void save_transfer(const tf::domain::Transfer& transfer) = 0;
    virtual void delete_transfer(const std::string& id) = 0;
    virtual std::optional<tf::domain::Transfer> find_by_id(const std::string& id) = 0;
    virtual std::vector<tf::domain::Transfer> list() = 0;
    virtual void update_status(
        const std::string& id,
        tf::domain::TransferStatus status) = 0;
};

} // namespace tf::application