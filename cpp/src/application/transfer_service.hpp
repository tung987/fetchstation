#pragma once

#include "../domain/transfer.hpp"
#include "transfer_manager.hpp"
#include "transfer_settings_repository.hpp"

#include <optional>
#include <string>
#include <vector>

namespace tf::application
{

class TransferService
{
public:
    virtual ~TransferService() = default;

    virtual std::optional<tf::domain::Transfer> create(
        const std::string& owner_user_id,
        const std::string& source,
        const std::string& destination) = 0;

    // As above, with settings that apply from the moment it starts.
    virtual std::optional<tf::domain::Transfer> create(
        const std::string& owner_user_id,
        const std::string& source,
        const std::string& destination,
        const TransferSettings& settings) = 0;

    virtual std::vector<tf::domain::Transfer> list_for_user(
        const std::string& owner_user_id) = 0;

    virtual std::optional<tf::domain::Transfer> find_by_id(
        const std::string& id,
        const std::string& owner_user_id) = 0;

    virtual bool reorder(const std::string& id, const std::string& after_id,
                         const std::string& owner_user_id) { return false; }

    virtual bool pause(const std::string& id, const std::string& owner_user_id) = 0;
    virtual bool resume(const std::string& id, const std::string& owner_user_id) = 0;
    virtual bool cancel(const std::string& id, const std::string& owner_user_id) = 0;
    virtual bool delete_transfer(const std::string& id, const std::string& owner_user_id) = 0;
    virtual bool dequeue(const std::string&, const std::string&) { return false; }
    virtual bool force_stop(const std::string&, const std::string&) { return false; }
    virtual bool restart(const std::string&, const std::string&) { return false; }
    virtual bool remove_data(const std::string&, const std::string&) { return false; }
};

} // namespace tf::application