#pragma once

#include "../../application/event_bus.hpp"

#include <functional>
#include <mutex>
#include <vector>

namespace tf::infrastructure::events
{

class InMemoryEventBus final : public tf::application::EventBus
{
public:
    using Handler = std::function<void(const tf::domain::TransferEvent&)>;

    void subscribe(EventHandler handler) override
    {
        std::lock_guard lock(mutex_);
        handlers_.push_back(std::move(handler));
    }

    void publish(const tf::domain::TransferEvent& event) override
    {
        // Handlers run without the lock so that they may publish or subscribe.
        std::vector<Handler> handlers;
        {
            std::lock_guard lock(mutex_);
            handlers = handlers_;
        }
        for (const auto& handler : handlers)
        {
            handler(event);
        }
    }

private:
    std::mutex mutex_;
    std::vector<Handler> handlers_;
};

} // namespace tf::infrastructure::events