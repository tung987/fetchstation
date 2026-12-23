#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"

#include "../../application/event_bus.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../domain/transfer_event.hpp"

#include <memory>
#include <string>
#include <mutex>
#include <vector>

namespace tf::infrastructure::web
{

// Streams transfer events to browsers as Server-Sent Events. Each client only
// receives events for transfers it owns, and only while its session is valid.
class EventStreamController : public drogon::HttpController<EventStreamController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(EventStreamController::stream_events, "/api/events", drogon::Get);
    METHOD_LIST_END

    EventStreamController(tf::application::EventBus& event_bus,
                          tf::application::TransferRepository& transfers)
        : transfers_(transfers)
    {
        // Subscribe once: the bus has no unsubscribe, so per-client handlers
        // would accumulate for the life of the process.
        event_bus.subscribe([this](const tf::domain::TransferEvent& event) { broadcast(event); });
    }

    void stream_events(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        const auto user_id = SharedControllerBase::get_user_id(request);
        if (user_id.empty())
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }
        const auto attributes = request->attributes();
        const auto session_id = attributes->find("fs_session_id")
            ? attributes->get<std::string>("fs_session_id")
            : request->getCookie("fs_session");

        auto response = drogon::HttpResponse::newAsyncStreamResponse(
            [this, user_id, session_id](drogon::ResponseStreamPtr stream) {
                stream->send(": connected\n\n");
                auto client = std::make_shared<Client>();
                client->stream = std::move(stream);
                client->user_id = user_id;
                client->session_id = session_id;
                std::lock_guard lock(clients_mutex_);
                clients_.push_back(std::move(client));
            },
            true  // disableKickoffTimeout — keep stream alive indefinitely
        );
        // Set through the API: a Content-Type added as a plain header is
        // overridden by the default text/html, which EventSource rejects.
        response->setContentTypeString("text/event-stream");
        response->addHeader("Cache-Control", "no-cache");
        callback(response);
    }

private:
    struct Client
    {
        drogon::ResponseStreamPtr stream;
        std::string user_id;
        std::string session_id;
    };

    void broadcast(const tf::domain::TransferEvent& event)
    {
        std::lock_guard lock(clients_mutex_);
        if (clients_.empty()) return;
        const auto transfer = transfers_.find_by_id(event.transfer_id);
        if (!transfer) return;

        const auto data = format_sse_event(event);
        std::erase_if(clients_, [&](const auto& client) {
            if (client->user_id != transfer->owner_user_id) return false;
            auto* auth = SharedControllerBase::get_auth_service();
            const auto user = auth ? auth->authenticate_session(client->session_id) : std::nullopt;
            if (user && user->id == client->user_id && client->stream->send(data)) return false;
            client->stream->close();
            return true;
        });
    }

    static std::string format_sse_event(const tf::domain::TransferEvent& event)
    {
        std::string result;
        result += "event: transfer\n";
        result += "data: ";

        switch (event.type)
        {
            case tf::domain::TransferEventType::Created:
                result += R"({"type":"Created","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::Queued:
                result += R"({"type":"Queued","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::Started:
                result += R"({"type":"Started","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::ProgressUpdated:
                result += R"({"type":"ProgressUpdated","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::Paused:
                result += R"({"type":"Paused","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::Resumed:
                result += R"({"type":"Resumed","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::Completed:
                result += R"({"type":"Completed","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::Failed:
                result += R"({"type":"Failed","transfer_id":")" + event.transfer_id + "\"}";
                break;
            case tf::domain::TransferEventType::Removed:
                result += R"({"type":"Removed","transfer_id":")" + event.transfer_id + "\"}";
                break;
        }

        result += "\n\n";
        return result;
    }

    tf::application::TransferRepository& transfers_;
    std::mutex clients_mutex_;
    std::vector<std::shared_ptr<Client>> clients_;
};

} // namespace tf::infrastructure::web