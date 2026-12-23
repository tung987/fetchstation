#pragma once

#include "../domain/transfer_event.hpp"

#include <functional>

namespace tf::application
{

class EventBus
{
public:
    using EventHandler = std::function<void(const tf::domain::TransferEvent&)>;

    virtual ~EventBus() = default;

    virtual void publish(const tf::domain::TransferEvent& event) = 0;
    virtual void subscribe(EventHandler handler) = 0;
};

} // namespace tf::application