#pragma once

#include "../../application/torrent_search_engine.hpp"
#include "../rss_feed_parser.hpp"
#include <curl/curl.h>
#include <json/json.h>
#include <algorithm>
#include <cctype>
#include <functional>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace tf::infrastructure::engines
{

class ApiTorrentSearchEngine : public tf::application::TorrentSearchEngine
{
public:
    // `key` gives the API key of sites that need one.
    ApiTorrentSearchEngine(std::string name, std::string endpoint, std::function<std::string()> key = {})
        : name_(std::move(name)), endpoint_(std::move(endpoint)), key_(std::move(key)) {}

    std::string name() const override { return name_; }
    bool ready() const override { return !key_ || !key_().empty(); }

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

        // TorrentClaw lists titles, each with its torrents.
        Json::Value nested(Json::arrayValue);
        for (const auto& entry : *entries)
            if (entry.isObject() && entry["torrents"].isArray())
                for (const auto& torrent : entry["torrents"]) nested.append(torrent);
        if (!nested.empty()) entries = &nested;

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
            if (result.name.empty()) result.name = text("rawTitle");
            result.magnet_or_download_url = text("magnet");
            if (result.magnet_or_download_url.empty())
                result.magnet_or_download_url = text("magnet_or_download_url");
            if (result.magnet_or_download_url.empty())
                result.magnet_or_download_url = text("magnetUrl");
            if (result.magnet_or_download_url.empty())
                result.magnet_or_download_url = text("download");
            if (result.magnet_or_download_url.empty())
            {
                auto hash = text("info_hash");
                if (hash.empty()) hash = text("infohash");
                if (hash.empty()) hash = text("infoHash");
                if (hash.find_first_not_of('0') != std::string::npos)  // Zeros mean "no results"
                    result.magnet_or_download_url = magnet(hash, result.name);
            }
            result.size = std::max<int64_t>(0, entry.isMember("size_bytes") ? number("size_bytes") :
                entry.isMember("sizeBytes") ? number("sizeBytes") : number("size"));
            result.seeds = static_cast<int>(std::clamp<int64_t>(
                entry.isMember("seeders") ? number("seeders") : number("seeds"), 0, INT32_MAX));
            result.peers = static_cast<int>(std::clamp<int64_t>(
                entry.isMember("leechers") ? number("leechers") : number("peers"), 0, INT32_MAX));
            result.engine_name = engine;
            if (!result.name.empty() && !result.magnet_or_download_url.empty())
                results.push_back(std::move(result));
        }
        // It leaves out the links, without an error, if it does not know the key.
        if (!nested.empty() && results.empty())
            throw tf::application::SearchProblem("the API key was not accepted");
        return results;
    }

    // For sites that answer a search with an RSS feed of magnet links. They
    // tell neither the size nor the number of seeds.
    static std::vector<tf::application::SearchResult> parse_feed(const std::string& engine, const std::string& body)
    {
        if (body.find("<rss") == std::string::npos) throw std::runtime_error("Invalid torrent search response");
        std::vector<tf::application::SearchResult> results;
        for (const auto& item : RssFeedParser::parse(body, engine))
        {
            static constexpr std::string_view start = "magnet:?xt=urn:btih:";
            const std::string_view link = item.enclosure_url;
            if (item.title.empty() || !link.starts_with(start)) continue;
            const auto hash = link.substr(start.size(), link.find('&') - start.size());
            if ((hash.size() != 32 && hash.size() != 40) ||
                !std::all_of(hash.begin(), hash.end(), [](unsigned char c) { return std::isalnum(c); })) continue;

            // Some links have hundreds of trackers, and none has a name.
            tf::application::SearchResult result;
            result.magnet_or_download_url = magnet(std::string(hash), item.title);
            for (auto at = link.find("&tr="); at != std::string_view::npos;)
            {
                const auto next = link.find('&', at + 1);
                const auto tracker = link.substr(at, next == std::string_view::npos ? next : next - at);
                if (result.magnet_or_download_url.size() + tracker.size() > 2000) break;
                if (tracker.size() > 4 && result.magnet_or_download_url.find(tracker) == std::string::npos)
                    result.magnet_or_download_url += tracker;
                at = next == std::string_view::npos ? next : link.find("&tr=", next);
            }
            result.name = item.title;
            result.seeds = result.peers = -1;
            result.engine_name = engine;
            results.push_back(std::move(result));
            if (results.size() == 200) break;  // The newest
        }
        return results;
    }

    std::vector<tf::application::SearchResult> search(const std::string& query) override
    {
        const auto key = key_ ? key_() : std::string();
        if (!ready()) throw tf::application::SearchProblem("needs an API key");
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
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "FetchStation/" FS_VERSION);
        curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);  // These sites change address
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        // curl does not pass this header on to another site.
        curl_slist* headers = key.empty() ? nullptr : curl_slist_append(nullptr, ("Authorization: Bearer " + key).c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        const auto status = curl_easy_perform(curl);
        long http_status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        curl_easy_cleanup(curl);
        curl_slist_free_all(headers);
        if (status == CURLE_OK && !key.empty() && (http_status == 401 || http_status == 403))
            throw tf::application::SearchProblem("the API key was not accepted");
        if (status == CURLE_OK && http_status == 429)
            throw tf::application::SearchProblem("too many searches, try again in a minute");
        if (status != CURLE_OK || http_status != 200)
            throw std::runtime_error("Torrent search provider unavailable");
        return body.starts_with('<') ? parse_feed(name_, body) : parse(name_, body);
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
    std::function<std::string()> key_;
};

inline std::vector<std::unique_ptr<tf::application::TorrentSearchEngine>>
default_torrent_search_engines(std::function<std::string()> torrentclaw_key = {})
{
    std::vector<std::unique_ptr<tf::application::TorrentSearchEngine>> engines;
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "The Pirate Bay", "https://apibay.org/q.php?q="));
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "Torrents-CSV", "https://torrents-csv.com/service/search?size=50&q="));
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "BitSearch", "https://bitsearch.eu/api/v1/search?q="));
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "DMHY", "https://share.dmhy.org/topics/rss/rss.xml?keyword="));
    engines.push_back(std::make_unique<ApiTorrentSearchEngine>(
        "TorrentClaw", "https://torrentclaw.com/api/v1/search?availability=available&limit=50&q=",
        torrentclaw_key ? std::move(torrentclaw_key) : [] { return std::string(); }));
    return engines;
}

} // namespace tf::infrastructure::engines