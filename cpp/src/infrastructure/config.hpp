#pragma once

#include <string>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <iostream>

namespace tf::infrastructure
{

// Application configuration loaded from config.toml.
// Minimal TOML parser — handles key = value pairs and [section] headers.
struct AppConfig
{
    // Server
    std::string host = "0.0.0.0";
    int port = 8080;
    int https_port = 0;            // 0 turns HTTPS off
    bool https_redirect = false;   // Send browsers from HTTP to HTTPS
    std::string tls_certificate;   // PEM files; empty means the server makes its own
    std::string tls_key;

    std::string download_root = "/downloads";
    std::string log_directory = "/var/lib/fetchstation/logs";
    std::string upload_dir = "/var/lib/fetchstation/uploads";  // Uploaded .torrent files
    std::string web_root;   // Templates, CSS and JavaScript; empty finds them beside the program
    std::string state_dir;  // Torrent progress; empty means "resume" beside the database

    // Database
    std::string database_path = "fetchstation.db";
    std::string backup_dir = "/var/lib/fetchstation/backups";

    // Security (Argon2id)
    int argon2_iterations = 3;
    int argon2_memory_kb = 65536;

    // Protocols
    bool bittorrent_enabled = true;
    bool http_enabled = true;
    bool youtube_enabled = true;
    bool ed2k_enabled = false;
    int ed2k_port = 4662;                   // Incoming eD2k connections
    std::vector<std::string> ed2k_servers;  // host:port

    // Watch directories
    std::vector<std::string> watch_directory_paths;

    // RSS feeds
    std::vector<std::string> rss_feed_urls;

    // Poll interval (ms) for the transfer scheduler background loop
    int poll_interval_ms = 1000;

    static AppConfig load(const std::string& path)
    {
        AppConfig config;

        std::ifstream file(path);
        if (!file.is_open())
        {
            return config; // Return defaults if file doesn't exist
        }

        std::string current_section;
        std::string line;

        while (std::getline(file, line))
        {
            // Trim whitespace
            auto start = line.find_first_not_of(" \t\r");
            if (start == std::string::npos) continue;
            auto end = line.find_last_not_of(" \t\r");
            line = line.substr(start, end - start + 1);

            // Skip empty lines and comments
            if (line.empty() || line[0] == '#') continue;

            // Section header: [section]
            if (line[0] == '[')
            {
                auto close = line.find(']');
                if (close != std::string::npos)
                {
                    current_section = line.substr(1, close - 1);
                }
                continue;
            }

            // Key = value pair
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;

            std::string key = line.substr(0, eq);
            std::string value = line.substr(eq + 1);

            // Trim key and value
            key = trim(key);
            value = trim(value);

            // Remove inline comments (but not inside strings)
            auto comment_pos = find_inline_comment(value);
            if (comment_pos != std::string::npos)
            {
                value = trim(value.substr(0, comment_pos));
            }

            // Strip quotes from string values
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            {
                value = value.substr(1, value.size() - 2);
            }

            // Remove trailing comma for arrays
            if (!value.empty() && value.back() == ',')
            {
                value.pop_back();
                value = trim(value);
            }

            // Assign based on section + key
            try { assign_value(config, current_section, key, value); }
            catch (const std::logic_error&)
            {
                throw std::runtime_error("Invalid value for " + key + " in " + path + ": " + value);
            }
        }

        return config;
    }

private:
    static std::string trim(const std::string& s)
    {
        auto start = s.find_first_not_of(" \t");
        if (start == std::string::npos) return "";
        auto end = s.find_last_not_of(" \t");
        return s.substr(start, end - start + 1);
    }

    static std::string::size_type find_inline_comment(const std::string& value)
    {
        bool in_string = false;
        for (std::string::size_type i = 0; i < value.size(); ++i)
        {
            if (value[i] == '"') in_string = !in_string;
            else if (value[i] == '#' && !in_string) return i;
        }
        return std::string::npos;
    }

    static void assign_value(AppConfig& config, const std::string& section,
                             const std::string& key, const std::string& value)
    {
        if (section == "server")
        {
            if (key == "host") config.host = value;
            else if (key == "port") config.port = std::stoi(value);
            else if (key == "https_port") config.https_port = std::stoi(value);
            else if (key == "https_redirect") config.https_redirect = (value == "true");
            else if (key == "tls_certificate") config.tls_certificate = value;
            else if (key == "tls_key") config.tls_key = value;
            else if (key == "log_directory") config.log_directory = value;
        }
        else if (section == "downloads" || section == "paths")
        {
            if (key == "download_root" || key == "root") config.download_root = value;
            else if (key == "log_directory" || key == "log_dir") config.log_directory = value;
            else if (key == "backup_dir" && section == "paths") config.backup_dir = value;
            else if (key == "upload_dir" && section == "paths") config.upload_dir = value;
            else if (key == "state_dir" && section == "paths") config.state_dir = value;
            else if (key == "web_root" && section == "paths") config.web_root = value;
        }
        else if (section == "database")
        {
            if (key == "path") config.database_path = value;
        }
        else if (section == "security")
        {
            if (key == "argon2_iterations") config.argon2_iterations = std::stoi(value);
            else if (key == "argon2_memory_kb") config.argon2_memory_kb = std::stoi(value);
        }
        else if (section == "protocols")
        {
            if (key == "bittorrent_enabled") config.bittorrent_enabled = (value == "true");
            else if (key == "http_enabled") config.http_enabled = (value == "true");
            else if (key == "youtube_enabled") config.youtube_enabled = (value == "true");
            else if (key == "ed2k_enabled") config.ed2k_enabled = (value == "true");
            else if (key == "ed2k_port") config.ed2k_port = std::stoi(value);
            else if (key == "ed2k_servers") parse_string_array(config.ed2k_servers, value);
        }
        else if (section == "watch_directories")
        {
            if (key == "paths" && !value.empty())
            {
                // Parse comma-separated or bracket array
                parse_string_array(config.watch_directory_paths, value);
            }
        }
        else if (section == "rss_feeds")
        {
            if (key == "urls" && !value.empty())
            {
                parse_string_array(config.rss_feed_urls, value);
            }
        }
        else if (section == "scheduler")
        {
            if (key == "poll_interval_ms") config.poll_interval_ms = std::stoi(value);
        }
    }

    static void parse_string_array(std::vector<std::string>& out, const std::string& value)
    {
        // Handle [item1, item2] or just item1, item2
        std::string inner = value;
        if (!inner.empty() && inner.front() == '[') inner = inner.substr(1);
        if (!inner.empty() && inner.back() == ']') inner.pop_back();

        std::istringstream stream(inner);
        std::string item;
        while (std::getline(stream, item, ','))
        {
            item = trim(item);
            // Strip quotes
            if (item.size() >= 2 && item.front() == '"' && item.back() == '"')
            {
                item = item.substr(1, item.size() - 2);
            }
            if (!item.empty())
            {
                out.push_back(item);
            }
        }
    }
};

} // namespace tf::infrastructure