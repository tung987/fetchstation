#pragma once

#include <drogon/WebSocketController.h>
#include <json/json.h>

#include "../../application/event_bus.hpp"
#include "../../application/session_repository.hpp"
#include "../../application/transfer_repository.hpp"
#include "../../application/transfer_scheduler.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <mutex>
#include <unordered_map>
#include <set>
#include <string>
#include <vector>

namespace tf::infrastructure::web
{

struct WebSocketClientState
{
    std::string session_id;
    std::set<std::string> subscribed_transfers;
    bool authenticated{false};
    std::string user_id;
    bool monitor_subscribed{false};

    bool accepts(const std::string& transfer_id) const
    {
        return subscribed_transfers.empty() ||
               subscribed_transfers.contains(transfer_id);
    }

    void subscribe(const std::string& id)
    {
        subscribed_transfers.insert(id);
    }

    void unsubscribe(const std::string& id)
    {
        subscribed_transfers.erase(id);
    }
};

class EventWebSocketController final
    : public drogon::WebSocketController<EventWebSocketController, false>
{
public:
    WS_PATH_LIST_BEGIN
    WS_PATH_ADD("/ws");
    WS_PATH_LIST_END

    EventWebSocketController(tf::application::EventBus& events,
                             tf::application::SessionRepository& sessions,
                             tf::application::TransferRepository& transfers,
                             tf::application::TransferScheduler& scheduler)
        : sessions_(sessions), transfers_(transfers), scheduler_(scheduler)
    {
        events.subscribe([this](const tf::domain::TransferEvent& event) {
            broadcast(event);
        });
    }

    void handleNewConnection(const drogon::HttpRequestPtr& request,
                             const drogon::WebSocketConnectionPtr& conn) override
    {
        auto session_id = request->getCookie("fs_session");
        auto session = session_id.empty()
            ? std::nullopt : sessions_.find_by_id(session_id);
        if (!session || session->expires_at <= std::chrono::system_clock::now())
        {
            conn->shutdown(static_cast<drogon::CloseCode>(4001), "authentication required");
            return;
        }

        auto state = std::make_shared<WebSocketClientState>();
        state->session_id = session_id;
        state->user_id = session->user_id;
        state->authenticated = true;
        conn->setContext(state);
        {
            std::lock_guard lock(mutex_);
            connections_.push_back(conn);
        }
        Json::Value welcome;
        welcome["type"] = "connected";
        send(conn, welcome);
    }

    void handleConnectionClosed(const drogon::WebSocketConnectionPtr& conn) override
    {
        std::lock_guard lock(mutex_);
        std::erase_if(connections_, [&](const auto& item) {
            return item == conn;
        });
    }

    void handleNewMessage(const drogon::WebSocketConnectionPtr& conn,
                          std::string&& message,
                          const drogon::WebSocketMessageType& type) override
    {
        if (type != drogon::WebSocketMessageType::Text) return;
        auto state = conn->getContext<WebSocketClientState>();
        if (!state || !state->authenticated) return;

        auto session = sessions_.find_by_id(state->session_id);
        if (!session ||
            session->expires_at <= std::chrono::system_clock::now() ||
            session->user_id != state->user_id)
        {
            conn->shutdown(static_cast<drogon::CloseCode>(4001),
                           "session expired");
            return;
        }

        Json::Value input;
        Json::CharReaderBuilder reader;
        std::string errors;
        std::istringstream stream(message);
        if (!Json::parseFromStream(reader, stream, &input, &errors) ||
            !input.isObject() || !input["action"].isString())
        {
            Json::Value error;
            error["type"] = "error";
            error["message"] = "invalid JSON action";
            send(conn, error);
            return;
        }

        const auto action = input["action"].asString();
        if (action == "subscribe" || action == "unsubscribe")
        {
            if (!input["transfer_ids"].isArray()) return;
            Json::Value ids(Json::arrayValue);
            std::vector<std::string> authorized_ids;
            for (const auto& id : input["transfer_ids"])
            {
                if (!id.isString()) continue;
                auto transfer = transfers_.find_by_id(id.asString());
                if (transfer && transfer->owner_user_id == state->user_id)
                    authorized_ids.push_back(id.asString());
            }
            {
                std::lock_guard lock(mutex_);
                for (const auto& id : authorized_ids)
                {
                    if (action == "subscribe") state->subscribe(id);
                    else state->unsubscribe(id);
                }
                for (const auto& id : state->subscribed_transfers) ids.append(id);
            }
            Json::Value response;
            response["type"] = action == "subscribe" ? "subscribed" : "unsubscribed";
            response["transfer_ids"] = ids;
            send(conn, response);
        }
        else if (action == "get_stats")
        {
            Json::Value response;
            response["type"] = "stats_snapshot";
            response["transfers"] = Json::arrayValue;
            const auto& requested = input["transfer_id"];
            if (!requested.isNull() && !requested.isString())
            {
                Json::Value error;
                error["type"] = "error";
                error["message"] = "transfer_id must be a string";
                send(conn, error);
                return;
            }
            const auto requested_id = requested.isString() ? requested.asString() : "";
            for (const auto& transfer : transfers_.list())
            {
                if (transfer.owner_user_id != state->user_id ||
                    (!requested_id.empty() && requested_id != transfer.id)) continue;
                auto stats = scheduler_.get_stats(transfer.id);
                Json::Value item;
                item["transfer_id"] = transfer.id;
                item["status"] = static_cast<int>(transfer.status);
                item["progress"] = stats ? stats->progress : 0.0;
                item["download_rate"] = stats ? stats->download_rate : 0.0;
                item["upload_rate"] = stats ? stats->upload_rate : 0.0;
                item["downloaded_bytes"] = Json::Int64(stats ? stats->downloaded_bytes : 0);
                item["uploaded_bytes"] = Json::Int64(stats ? stats->uploaded_bytes : 0);
                item["total_bytes"] = Json::Int64(stats ? stats->total_bytes : transfer.total_bytes);
                item["num_seeds"] = stats ? stats->num_seeds : 0;
                item["num_peers"] = stats ? stats->num_peers : 0;
                item["eta_seconds"] = stats ? stats->eta_seconds : -1.0;
                item["state"] = stats ? stats->state : "";
                response["transfers"].append(item);
            }
            send(conn, response);
        }
        else if (action == "ping")
        {
            Json::Value pong;
            pong["type"] = "pong";
            send(conn, pong);
        }
        else if (action == "subscribe_monitor")
        {
            bool newly_subscribed = false;
            {
                std::lock_guard lock(mutex_);
                newly_subscribed = !state->monitor_subscribed;
                state->monitor_subscribed = true;
            }
            send_monitor_stats(conn);
            if (newly_subscribed)
                schedule_monitor_update(conn);
        }
    }

private:
    static void send(const drogon::WebSocketConnectionPtr& conn,
                     const Json::Value& value)
    {
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        conn->send(Json::writeString(writer, value));
    }

    void broadcast(const tf::domain::TransferEvent& event)
    {
        static constexpr const char* names[] = {
            "Created", "Queued", "Started", "ProgressUpdated", "Paused",
            "Resumed", "Completed", "Failed", "Removed"
        };
        Json::Value response;
        response["type"] = "transfer_event";
        response["event"]["type"] = names[static_cast<int>(event.type)];
        response["event"]["transfer_id"] = event.transfer_id;

        auto transfer = transfers_.find_by_id(event.transfer_id);
        if (transfer)
        {
            response["event"]["status"] = static_cast<int>(transfer->status);
            response["event"]["total_bytes"] = Json::Int64(transfer->total_bytes);
        }
        std::vector<drogon::WebSocketConnectionPtr> recipients;
        {
            std::lock_guard lock(mutex_);
            if (transfer)
                transfer_owners_[event.transfer_id] = transfer->owner_user_id;

            const auto owner = transfer_owners_.find(event.transfer_id);
            std::erase_if(connections_, [](const auto& conn) {
                return !conn || !conn->connected();
            });
            if (owner != transfer_owners_.end())
            {
                for (const auto& conn : connections_)
                {
                    auto state = conn->getContext<WebSocketClientState>();
                    if (state && state->authenticated &&
                        state->accepts(event.transfer_id) &&
                        owner->second == state->user_id)
                        recipients.push_back(conn);
                }
            }
            if (event.type == tf::domain::TransferEventType::Removed)
                transfer_owners_.erase(event.transfer_id);
        }
        for (const auto& conn : recipients)
        {
            auto state = conn->getContext<WebSocketClientState>();
            if (!state) continue;
            auto session = sessions_.find_by_id(state->session_id);
            if (!session ||
                session->expires_at <= std::chrono::system_clock::now() ||
                session->user_id != state->user_id)
            {
                conn->shutdown(static_cast<drogon::CloseCode>(4001),
                               "session expired");
                continue;
            }
            send(conn, response);
        }
    }

    void schedule_monitor_update(
        const drogon::WebSocketConnectionPtr& conn)
    {
        // Retain only a weak reference: a monitor subscription must not
        // keep a disconnected client alive.
        std::weak_ptr<drogon::WebSocketConnection> weak_conn = conn;
        drogon::app().getLoop()->runAfter(5.0, [this, weak_conn] {
            auto connected = weak_conn.lock();
            if (!connected || !connected->connected()) return;
            auto state = connected->getContext<WebSocketClientState>();
            if (!state || !state->authenticated || !state->monitor_subscribed)
                return;
            auto session = sessions_.find_by_id(state->session_id);
            if (!session ||
                session->expires_at <= std::chrono::system_clock::now() ||
                session->user_id != state->user_id)
            {
                connected->shutdown(static_cast<drogon::CloseCode>(4001),
                                    "session expired");
                return;
            }
            send_monitor_stats(connected);
            schedule_monitor_update(connected);
        });
    }

    static void send_monitor_stats(const drogon::WebSocketConnectionPtr& conn)
    {
        Json::Value response;
        response["type"] = "monitor_stats";
        response["cpu"] = Json::objectValue;
        response["memory"] = Json::objectValue;
        response["disk"] = Json::arrayValue;
        std::ifstream load("/proc/loadavg");
        double load_average = 0;
        if (load >> load_average)
        {
            response["load_average"] = load_average;
            response["cpu"]["load_average_1m"] = load_average;
        }
        std::ifstream mem("/proc/meminfo");
        std::string key, units;
        std::uint64_t value = 0;
        while (mem >> key >> value >> units)
        {
            if (key == "MemTotal:")
            {
                response["memory_total_kib"] = Json::UInt64(value);
                response["memory"]["total_kib"] = Json::UInt64(value);
            }
            if (key == "MemAvailable:")
            {
                response["memory_available_kib"] = Json::UInt64(value);
                response["memory"]["available_kib"] = Json::UInt64(value);
            }
        }
        send(conn, response);
    }

    tf::application::SessionRepository& sessions_;
    tf::application::TransferRepository& transfers_;
    tf::application::TransferScheduler& scheduler_;
    std::mutex mutex_;
    std::vector<drogon::WebSocketConnectionPtr> connections_;
    std::unordered_map<std::string, std::string> transfer_owners_;
};

} // namespace tf::infrastructure::web