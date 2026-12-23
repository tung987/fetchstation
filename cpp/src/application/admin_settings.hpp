#pragma once
#include "admin_settings_repository.hpp"
#include "transfer_settings_repository.hpp"
#include "../infrastructure/config.hpp"
#include <json/json.h>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>

namespace tf::application
{
class AdminSettings
{
public:
    explicit AdminSettings(AdminSettingsRepository& repository,
                           const tf::infrastructure::AppConfig& config)
        : repository_(repository), config_(config) {}

    static constexpr std::array<const char*, 9> categories{
        "server", "transfer", "control", "webapp", "index", "directory", "stats", "activity", "search"};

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
            for (const auto* name : {"The Pirate Bay", "Torrents-CSV", "BitSearch"})
                value["enabled_engines"].append(name);
            value["engine_order"] = value["enabled_engines"];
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

    // Called after any change, so that running services can apply it.
    void on_change(std::function<void()> handler) { changed_ = std::move(handler); }

private:
    static bool valid_type(const Json::Value& expected, const Json::Value& actual)
    {
        if (expected.isBool()) return actual.isBool();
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
