#pragma once

#include "authentication_service.hpp"
#include "event_bus.hpp"
#include "queue_manager.hpp"
#include "transfer_manager.hpp"
#include "transfer_repository.hpp"
#include "transfer_service.hpp"
#include "user_repository.hpp"
#include "user_settings_repository.hpp"

namespace tf::application
{

class Application
{
public:
    Application(
        TransferManager& transfer_manager,
        QueueManager& queue_manager,
        EventBus& event_bus,
        TransferRepository& transfer_repository,
        UserRepository& user_repository,
        UserSettingsRepository& user_settings_repository,
        AuthenticationService& authentication_service,
        TransferService& transfer_service)
        : transfer_manager_(transfer_manager),
          queue_manager_(queue_manager),
          event_bus_(event_bus),
          transfer_repository_(transfer_repository),
          user_repository_(user_repository),
          user_settings_repository_(user_settings_repository),
          authentication_service_(authentication_service),
          transfer_service_(transfer_service)
    {
    }

    TransferManager& transfer_manager()
    {
        return transfer_manager_;
    }

    UserRepository& user_repository()
    {
        return user_repository_;
    }

    UserSettingsRepository& user_settings_repository()
    {
        return user_settings_repository_;
    }

    AuthenticationService& authentication_service()
    {
        return authentication_service_;
    }

    TransferService& transfer_service()
    {
        return transfer_service_;
    }

private:
    TransferManager& transfer_manager_;
    QueueManager& queue_manager_;
    EventBus& event_bus_;
    TransferRepository& transfer_repository_;
    UserRepository& user_repository_;
    UserSettingsRepository& user_settings_repository_;
    AuthenticationService& authentication_service_;
    TransferService& transfer_service_;
};

} // namespace tf::application