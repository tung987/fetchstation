#pragma once

#include "../../application/torrent_search_engine.hpp"
#include <curl/curl.h>
#include <json/json.h>
#include <algorithm>
#include <cctype>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace tf::infrastructure::engines
{

class ApiTorrentSearchEngine : public tf::application::TorrentSearchEngine
{
public:
    ApiTorrentSearchEngine(std::string name, std::string endpoint)
        : name_(std::move(name)), endpoint_(std::move(endpoint)) {}

    std::string name() const override { return name_; }

    static std::vector<tf::application::SearchResult> parse(
        const std::string& engine, const std::string& body)
    {
        Json::Value root;
        Json::CharReaderBuilder builder;
        std::string errors;
        std::istringstream stream(body);
        if (!Json::parseFromStream(builder, stream, &root, &errors))
            throw std::runtime_error("Invalid torrent search response");

        const Json::Value* entries = &root;
        if (root.isObject())
        {
            if (root.isMember("results")) entries = &root["results"];
            else if (root.isMember("torrents")) entries = &root["torrents"];
        }
        if (!entries->isArray())
            throw std::runtime_error("Unexpected torrent search response");

        std::vector<tf::application::SearchResult> results;
        for (const auto& entry : *entries)
        {
            if (!entry.isObject()) continue;
            auto text = [&](const char* key) -> std::string {
                return entry.isMember(key) && entry[key].isString()
                    ? entry[key].asString() : "";
            };
            auto number = [&](const char* key) -> int64_t {
                const auto& value = entry[key];
                if (value.isIntegral()) return value.asInt64();
                if (value.isString())
                {
                    try { return std::stoll(value.asString()); }
                    catch (const std::exception&) {}
                }
                return 0;
            };
            tf::application::SearchResult result;
            result.name = text("name");
            if (result.name.empty()) result.name = text("title");
            result.magnet_or_download_url = text("magnet");
            if (result.magnet_or_download_url.empty())
                result.magnet_or_download_url = text("magnet_or_download_url");
            if (result.magnet_or_download_url.empty())
                result.magnet_or_download_url = text("download");
            if (result.magnet_or_download_url.empty())
            {
                auto hash = text("info_hash");
                if (hash.empty()) hash = text("infohash");
                if (hash.find_first_not_of('0') != std::string::npos)  // Zeros mean "no results"
                    result.magnet_or_download_url = magnet(hash, result.name);
            }
            result.size = std::max<int64_t>(0, entry.isMember("size_bytes") ? number("size_bytes") : number("size"));
            result.seeds = static_cast<int>(std::clamp<int64_t>(
                entry.isMember("seeders") ? number("seeders") : number("seeds"), 0, INT32_MAX));
            result.peers = static_cast<int>(std::clamp<int64_t>(
                entry.isMember("leechers") ? number("leechers") : number("peers"), 0, INT32_MAX));
            result.engine_name = engine;
            if (!result.name.empty() && !result.magnet_or_download_url.empty())
                results.push_back(std::move(result));
        }
        return results;
    }

    std::vector<tf::application::SearchResult> search(const std::string& query) override
    {
        CURL* curl = curl_easy_init();
        if (!curl) throw std::runtime_error("Cannot initialize HTTP client");
        char* encoded = curl_easy_escape(curl, query.c_str(), static_cast<int>(query.size()));
        if (!encoded)
        {
            curl_easy_cleanup(curl);
            throw std::runtime_error("Cannot encode query");
        }
        std::string url = endpoint_ + encoded;
        curl_free(encoded);
        std::string body;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
            +[](char* data, size_t size, size_t count, void* context) -> size_t {
                auto bytes = size * count;
                static_cast<std::string*>(context)->append(data, bytes);
                return bytes;
            });
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "FetchStation/" FS_VERSION);
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);  // These sites change address
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        const auto status = curl_easy_perform(curl);
        long http_status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        curl_easy_cleanup(curl);
        if (status != CURLE_OK || http_status != 200)
            throw std::runtime_error("Torrent search provider unavailable");
        return parse(name_, body);
    }

private:
    // These sites give only a hash. The name and some public trackers let the
    // download start without a long search for its first peers.
    static std::string magnet(const std::string& hash, const std::string& name)
    {
        std::string link = "magnet:?xt=urn:btih:" + hash + "&dn=" + encode(name);
        for (const auto* tracker : {"udp://tracker.opentrackr.org:1337/announce", "udp://open.stealth.si:80/announce",
                                    "udp://exodus.desync.com:6969/announce", "udp://tracker.torrent.eu.org:451/announce"})
            link += "&tr=" + encode(tracker);
        return link;
    }

    static std::string encode(const std::string& text)
    {
        static constexpr char digits[] = "0123456789ABCDEF";
        std::string result;
        for (const unsigned char c : text)
            if (c < 128 && (std::isalnum(c) || c == '-' || c == '_' || c == '.')) result += static_cast<char>(c);
            else { result += '%'; result += digits[c >> 4]; result += digits[c & 15]; }
        return result;
    }

    std::string name_;
    std::string endpoint_;
};

inline std::vector<std::unique_ptr<tf::application::TorrentSearchEngine>>
default_torrent_search_engines()
{
    std::vector<std::unique_ptr<tf::application::TorrentSearchEngine>> engines;
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "The Pirate Bay", "https://apibay.org/q.php?q="));
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "Torrents-CSV", "https://torrents-csv.com/service/search?size=50&q="));
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "BitSearch", "https://bitsearch.eu/api/v1/search?q="));
    return engines;
}

} // namespace tf::infrastructure::engines