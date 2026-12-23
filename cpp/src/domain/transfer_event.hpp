#pragma once

#include <chrono>
#include <string>

namespace tf::domain
{

enum class TransferEventType
{
    Created,
    Queued,
    Started,
    ProgressUpdated,
    Paused,
    Resumed,
    Completed,
    Failed,
    Removed
};

struct TransferEvent
{
    std::string transfer_id;
    TransferEventType type;
    std::chrono::system_clock::time_point occurred_at{};
};

} // namespace tf::domain