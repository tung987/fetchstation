#pragma once

#include "event_bus.hpp"
#include "queue_manager.hpp"
#include "transfer_manager.hpp"
#include "transfer_repository.hpp"

#include <chrono>
#include <vector>

namespace tf::application
{

class DefaultTransferManager final : public TransferManager
{
public:
    DefaultTransferManager(
        TransferRepository& transfer_repository,
        QueueManager& queue_manager,
        EventBus& event_bus)
        : transfer_repository_(transfer_repository),
          queue_manager_(queue_manager),
          event_bus_(event_bus)
    {
    }

    void enqueue(const tf::domain::Transfer& transfer) override
    {
        transfer_repository_.save(transfer);
        queue_manager_.enqueue(transfer);

        event_bus_.publish({
            transfer.id,
            tf::domain::TransferEventType::Created,
            std::chrono::system_clock::now()});

        event_bus_.publish({
            transfer.id,
            tf::domain::TransferEventType::Queued,
            std::chrono::system_clock::now()});
    }

    void save_transfer(const tf::domain::Transfer& transfer) override
    {
        transfer_repository_.save(transfer);
    }

    void delete_transfer(const std::string& id) override
    {
        transfer_repository_.delete_transfer(id);
    }

    std::optional<tf::domain::Transfer> find_by_id(const std::string& id) override
    {
        return transfer_repository_.find_by_id(id);
    }

    std::vector<tf::domain::Transfer> list() override
    {
        return transfer_repository_.list();
    }

    void update_status(
        const std::string& id,
        tf::domain::TransferStatus status) override
    {
        transfer_repository_.update_status(id, status);
    }

private:
    TransferRepository& transfer_repository_;
    QueueManager& queue_manager_;
    EventBus& event_bus_;
};

} // namespace tf::application