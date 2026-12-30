#pragma once
#include "admin_settings_repository.hpp"
#include "speed_schedule.hpp"
#include "transfer_settings_repository.hpp"
#include "../infrastructure/config.hpp"
#include <json/json.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace tf::application
{
class AdminSettings
{
public:
    explicit AdminSettings(AdminSettingsRepository& repository,
                           const tf::infrastructure::AppConfig& config)
        : repository_(repository), config_(config) {}

    static constexpr std::array<const char*, 16> categories{
        "server", "transfer", "control", "schedule", "rss", "notify", "network", "usenet", "ed2k", "backup", "webapp", "index", "directory", "stats", "activity", "search"};

    static Json::Value defaults(const std::string& category,
                                const tf::infrastructure::AppConfig& config)
    {
        Json::Value value(Json::objectValue);
        if (category == "server")
        {
            value["download_root"] = config.download_root;
            value["temp_dir"] = config.upload_dir + "/tmp";
            value["max_concurrent_transfers"] = 5;
            value["min_free_space_gb"] = 5;
            value["poll_interval_ms"] = config.poll_interval_ms;
            value["monitor_update_interval"] = 5;
        }
        else if (category == "transfer")
        {
            value["default_destination"] = config.download_root;
            value["default_max_upload_rate"] = 0;
            value["default_max_download_rate"] = 0;
            value["default_max_connections"] = 100;
            value["auto_start_on_add"] = true;
            value["rss_auto_download"] = false;
            value["process_names"] = Json::arrayValue;
            for (const auto* name : {"rtorrent", "transmission-daemon", "aria2c", "youtube-dl", "yt-dlp"})
                value["process_names"].append(name);
        }
        else if (category == "control")
        {
            value["queue_enabled"] = true;
            value["completion_action"] = "none";
            value["seed_on_complete"] = true;
            value["seed_ratio_limit"] = 0.0;
        }
        else if (category == "schedule")
        {
            value["schedule_enabled"] = false;
            value["schedule_days"] = Json::arrayValue;
            for (const auto* day : SpeedSchedule::kDays) value["schedule_days"].append(day);
            value["schedule_from"] = "08:00";
            value["schedule_to"] = "23:00";
            value["schedule_download_rate"] = 1024 * 1024;
            value["schedule_upload_rate"] = 256 * 1024;
        }
        else if (category == "rss")
        {
            value["rss_include"] = Json::arrayValue;
            value["rss_exclude"] = Json::arrayValue;
        }
        else if (category == "notify")
        {
            value["notify_completed"] = true;
            value["notify_failed"] = true;
            value["notify_waiting"] = true;
            for (const auto* key : {"telegram_token", "telegram_chat", "ntfy_url", "ntfy_token", "webhook_url", "discord_url",
                                    "whatsapp_token", "whatsapp_phone_id", "whatsapp_to", "whatsapp_template",
                                    "smtp_url", "smtp_user", "smtp_password", "email_from", "email_to"})
                value[key] = "";
            value["whatsapp_language"] = "en";
        }
        else if (category == "usenet")
        {
            value["usenet_host"] = "";
            value["usenet_port"] = 563;
            value["usenet_tls"] = true;
            value["usenet_user"] = "";
            value["usenet_password"] = "";
            value["usenet_connections"] = 8;
            value["usenet_unpack"] = true;
        }
        else if (category == "ed2k")
        {
            value["ed2k_kad"] = true;
            value["ed2k_nodes_url"] = "http://upd.emule-security.org/nodes.dat";
            value["ed2k_share"] = false;  // Others see this server's address and what it shares
            value["ed2k_upload_slots"] = 3;
            value["ed2k_upload_rate"] = 100 * 1024;
        }
        else if (category == "network")
        {
            value["torrent_interface"] = "";
            value["torrent_proxy"] = "";
            value["torrent_proxy_user"] = "";
            value["torrent_proxy_password"] = "";
        }
        else if (category == "backup")
        {
            value["backup_enabled"] = true;
            value["backup_interval_hours"] = 24;
            value["backup_keep"] = 7;
        }
        else if (category == "webapp")
        {
            value["page_title"] = "FetchStation";
            value["items_per_page"] = 25;
        }
        else if (category == "index")
        {
            value["visible_columns"] = Json::arrayValue;
            for (const auto* column : {"name", "size", "progress", "speed", "peers", "status", "actions"})
                value["visible_columns"].append(column);
        }
        else if (category == "directory")
        {
            value["enable_home_dirs"] = false;
            value["watch_dir_paths"] = Json::arrayValue;
            for (const auto& path : config.watch_directory_paths)
                value["watch_dir_paths"].append(path);
        }
        else if (category == "search")
        {
            value["enabled_engines"] = Json::arrayValue;
            for (const auto* name : {"The Pirate Bay", "Torrents-CSV", "BitSearch", "DMHY", "TorrentClaw"})
                value["enabled_engines"].append(name);
            value["engine_order"] = value["enabled_engines"];
            value["torrentclaw_key"] = "";
        }
        else if (category == "activity")
        {
            value["activity_retention_days"] = 90;
        }
        else if (category == "stats")
        {
            value["stats_enabled"] = true;
            value["stats_retention_days"] = 90;
            value["stats_update_interval"] = 300;
        }
        return value;
    }

    Json::Value get(const std::string& category) const
    {
        auto result = defaults(category, config_);
        if (result.empty()) throw std::invalid_argument("Unknown settings category");
        Json::CharReaderBuilder reader;
        for (const auto& [key, text] : repository_.get(category))
        {
            if (!result.isMember(key)) continue;
            Json::Value parsed;
            std::string error;
            std::istringstream stream(text);
            if (Json::parseFromStream(reader, stream, &parsed, &error)
                && valid_type(result[key], parsed))
                result[key] = parsed;
        }
        return result;
    }

    bool update(const std::string& category, const Json::Value& changes)
    {
        auto schema = defaults(category, config_);
        if (schema.empty() || !changes.isObject()) return false;
        for (const auto& key : changes.getMemberNames())
            if (!schema.isMember(key) || !valid_type(schema[key], changes[key]))
                return false;
        if (changes.isMember("completion_action") && !valid_completion_activity(changes["completion_action"].asString()))
            return false;
        for (const auto& key : changes.getMemberNames())
            if (!valid_value(key, changes[key])) return false;
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        for (const auto& key : changes.getMemberNames())
            repository_.set(category, key, Json::writeString(writer, changes[key]));
        notify();
        return true;
    }

    void reset(const std::string& category)
    {
        repository_.clear(category);
        notify();
    }

    // Values that are not shown again once saved.
    static bool is_secret(const std::string& key)
    {
        return key == "telegram_token" || key == "ntfy_token" || key == "smtp_password" || key == "whatsapp_token" ||
               key == "discord_url" || key == "usenet_password" || key == "torrent_proxy_password" ||
               key == "torrentclaw_key";
    }

    // Host and port of "host:port", or an empty host if it is not one.
    static std::pair<std::string, int> parse_address(const std::string& text)
    {
        const auto colon = text.rfind(':');
        if (colon == std::string::npos || colon == 0 || text.size() - colon > 6 || text.size() - colon < 2) return {};
        int port = 0;
        for (const char c : text.substr(colon + 1))
        {
            if (c < '0' || c > '9') return {};
            port = port * 10 + c - '0';
        }
        const auto host = text.substr(0, colon);
        const bool plain = std::all_of(host.begin(), host.end(), [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '-' || c == '_'; });
        if (!plain || port < 1 || port > 65535) return {};
        return {host, port};
    }

    // Called after any change, so that running services can apply it.
    void on_change(std::function<void()> handler) { changed_ = std::move(handler); }

private:
    static bool valid_value(const std::string& key, const Json::Value& value)
    {
        if (key == "schedule_from" || key == "schedule_to") return SpeedSchedule::parse_time(value.asString()).has_value();
        if (key == "backup_interval_hours" || key == "backup_keep") return value.asInt() >= 1;
        if (key == "seed_ratio_limit") return value.asDouble() <= 1000;
        if (key == "usenet_port") return value.asInt() >= 1 && value.asInt() <= 65535;
        if (key == "usenet_connections") return value.asInt() >= 1 && value.asInt() <= 50;
        if (key == "ed2k_upload_slots") return value.asInt() >= 1 && value.asInt() <= 20;
        if (!value.isString() || value.asString().empty()) return true;
        const auto text = value.asString();
        const auto only = [&](const char* others) {
            return std::all_of(text.begin(), text.end(), [&](unsigned char c) { return c < 128 && (std::isalnum(c) || std::string_view(others).find(static_cast<char>(c)) != std::string_view::npos); });
        };
        if (key == "ntfy_url" || key == "webhook_url" || key == "ed2k_nodes_url") return text.starts_with("http://") || text.starts_with("https://");
        if (key == "smtp_url") return text.starts_with("smtp://") || text.starts_with("smtps://");
        if (key == "telegram_token") return only(":_-");
        if (key == "discord_url") return text.starts_with("https://") && only(":/._-?=&");
        if (key == "whatsapp_phone_id" || key == "whatsapp_to") return text.find_first_not_of("0123456789") == std::string::npos;
        if (key == "whatsapp_template" || key == "whatsapp_language" || key == "whatsapp_token") return only("_-.");
        if (key == "usenet_host") return only(".-");
        if (key == "usenet_user" || key == "usenet_password") return text.find_first_of("\r\n") == std::string::npos;
        if (key == "ntfy_token" || key == "torrentclaw_key") return only("_-.");
        if (key == "torrent_interface") return only("._-");
        if (key == "torrent_proxy") return !parse_address(text).first.empty();
        return true;
    }
    static bool valid_type(const Json::Value& expected, const Json::Value& actual)
    {
        if (expected.isBool()) return actual.isBool();
        // Checked first, since jsoncpp also calls 0.0 an integer.
        if (expected.type() == Json::realValue) return actual.isNumeric() && actual.asDouble() >= 0;
        if (expected.isInt()) return actual.isInt() && actual.asInt() >= 0;
        if (expected.isString()) return actual.isString();
        if (expected.isArray())
        {
            if (!actual.isArray()) return false;
            for (const auto& item : actual)
                if (!item.isString()) return false;
            return true;
        }
        return false;
    }
    void notify() { if (changed_) changed_(); }

    AdminSettingsRepository& repository_;
    std::function<void()> changed_;
    tf::infrastructure::AppConfig config_;
};
}
