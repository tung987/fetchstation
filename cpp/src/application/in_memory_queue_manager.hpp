#pragma once

#include "queue_manager.hpp"

#include <deque>
#include <algorithm>
#include <mutex>

namespace tf::application
{

class InMemoryQueueManager final : public QueueManager
{
public:
    void enqueue(const tf::domain::Transfer& transfer) override
    {
        std::lock_guard lock(mutex_);
        queue_.push_back(transfer);
    }

    std::optional<tf::domain::Transfer> dequeue() override
    {
        std::lock_guard lock(mutex_);
        if (queue_.empty())
        {
            return std::nullopt;
        }

        auto transfer = queue_.front();
        queue_.pop_front();
        return transfer;
    }

    bool remove(const std::string& transfer_id) override
    {
        std::lock_guard lock(mutex_);
        const auto old_size = queue_.size();
        std::erase_if(queue_, [&](const auto& transfer) { return transfer.id == transfer_id; });
        return queue_.size() != old_size;
    }

    std::size_t size() const override
    {
        std::lock_guard lock(mutex_);
        return queue_.size();
    }

private:
    mutable std::mutex mutex_;
    std::deque<tf::domain::Transfer> queue_;
};

} // namespace tf::application