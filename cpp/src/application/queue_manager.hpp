#pragma once

#include "../domain/transfer.hpp"

#include <optional>

namespace tf::application
{

class QueueManager
{
public:
    virtual ~QueueManager() = default;

    virtual void enqueue(const tf::domain::Transfer& transfer) = 0;
    virtual std::optional<tf::domain::Transfer> dequeue() = 0;
    virtual bool remove(const std::string& transfer_id) { (void)transfer_id; return false; }
    virtual std::size_t size() const = 0;
};

} // namespace tf::application