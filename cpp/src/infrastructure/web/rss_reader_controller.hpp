#pragma once

#include "directory_browser_controller.hpp"
#include "history_controller.hpp"
#include "shared_controller_base.hpp"
#include "../rss_downloader.hpp"
#include "../persistence/sqlite_rss_repository.hpp"
#include "../../application/transfer_service.hpp"
#include "../../application/transfer_source.hpp"
#include "../../application/user_repository.hpp"
#include <drogon/HttpController.h>
#include <drogon/utils/Utilities.h>
#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tf::infrastructure::web
{
class RssReaderController : public drogon::HttpController<RssReaderController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(RssReaderController::reader_page, "/rss", drogon::Get);
    ADD_METHOD_TO(RssReaderController::feed_list, "/api/rss/feeds", drogon::Get);
    ADD_METHOD_TO(RssReaderController::feed_items, "/api/rss/feeds/{1}/items", drogon::Get);
    ADD_METHOD_TO(RssReaderController::refresh, "/api/rss/feeds/{1}/refresh", drogon::Post);
    ADD_METHOD_TO(RssReaderController::add_transfer, "/api/rss/items/{1}/transfer", drogon::Post);
    METHOD_LIST_END

    RssReaderController(persistence::SqliteRssRepository& rss,
                        tf::infrastructure::RssDownloader& downloader,
                        tf::application::TransferService& transfers,
                        tf::application::UserRepository& users)
        : rss_(rss), downloader_(downloader), transfers_(transfers), users_(users) {}

    void reader_page(const drogon::HttpRequestPtr& request,
                     std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }
        const auto user = users_.find_by_id(SharedControllerBase::get_user_id(request));
        const auto added = transfers_by_source(user ? user->id : "");
        const auto feeds = rss_.feeds();
        Json::Value data;
        data["is_admin"] = user && user->role == tf::domain::UserRole::Admin;
        data["has_feeds"] = !feeds.empty();
        data["feeds"] = Json::arrayValue;
        data["items"] = Json::arrayValue;

        std::vector<std::pair<Json::Int64, tf::domain::RssFeedItem>> items;
        for (const auto& feed : feeds)
        {
            Json::Value choice;
            choice["feed_id"] = Json::Int64(feed.id);
            choice["name"] = HistoryController::origin(feed.url);
            choice["checked"] = SharedControllerBase::format_time(feed.last_poll_at);
            data["feeds"].append(choice);
            for (auto& item : rss_.items(feed.url)) items.emplace_back(feed.id, std::move(item));
        }
        std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
            return a.second.published_at > b.second.published_at;
        });
        for (const auto& [feed_id, item] : items)
        {
            const auto transfer = added.find(source_of(item));
            auto title = item.title.empty() ? item.link : item.title;
            if (title.size() > 8 && title.ends_with(".torrent")) title.resize(title.size() - 8);
            Json::Value row;
            row["item_id"] = item.id;
            row["feed_id"] = feed_id;
            row["feed"] = HistoryController::origin(item.feed_url);
            row["link"] = web_link(item.link);
            row["title"] = title;
            row["kind"] = DirectoryBrowserController::kind_of(title);
            row["description"] = plain_text(item.description);
            row["size"] = item.enclosure_size > 0 ? SharedControllerBase::human_size(item.enclosure_size) : "";
            row["published"] = SharedControllerBase::format_time(item.published_at);
            row["transfer_id"] = transfer == added.end() ? "" : transfer->second;
            data["items"].append(row);
        }
        callback(SharedControllerBase::create_response(TemplateEngine::page_template(
            "FetchStation - RSS", TemplateEngine::render("rss", data), "rss", user ? user->username : "", extract_csrf_token(request))));
    }

    void feed_list(const drogon::HttpRequestPtr& request,
                   std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authenticated(request, callback)) return;
        Json::Value feeds(Json::arrayValue);
        for (const auto& feed : rss_.feeds())
        {
            Json::Value entry;
            entry["id"] = Json::Int64(feed.id);
            entry["url"] = feed.url;
            entry["last_poll_at"] = Json::Int64(feed.last_poll_at);
            entry["item_count"] = Json::Int64(feed.item_count);
            feeds.append(entry);
        }
        callback(SharedControllerBase::create_json_response(feeds));
    }

    void feed_items(const drogon::HttpRequestPtr& request,
                    std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                    std::string id)
    {
        if (!authenticated(request, callback)) return;
        const auto url = feed_url(id);
        if (url.empty()) { not_found(callback); return; }
        const auto added = transfers_by_source(SharedControllerBase::get_user_id(request));
        Json::Value items(Json::arrayValue);
        for (const auto& item : rss_.items(url))
        {
            Json::Value entry;
            entry["id"] = item.id;
            entry["feed_url"] = item.feed_url;
            entry["title"] = item.title;
            entry["link"] = item.link;
            entry["description"] = item.description;
            entry["enclosure_url"] = item.enclosure_url;
            entry["enclosure_size"] = Json::Int64(item.enclosure_size);
            entry["published_at"] = Json::Int64(item.published_at);
            entry["already_added"] = added.contains(source_of(item));
            items.append(entry);
        }
        callback(SharedControllerBase::create_json_response(items));
    }

    void refresh(const drogon::HttpRequestPtr& request,
                 std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                 std::string id)
    {
        if (!authenticated(request, callback)) return;
        auto url = feed_url(id);
        if (url.empty()) { not_found(callback); return; }
        if (!downloader_.refresh(url))
        {
            Json::Value error;
            error["error"] = "The feed could not be read";
            callback(SharedControllerBase::create_json_response(error, drogon::k502BadGateway));
            return;
        }
        Json::Value response;
        response["status"] = "refreshed";
        callback(SharedControllerBase::create_json_response(response));
    }

    void add_transfer(const drogon::HttpRequestPtr& request,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                      std::string id)
    {
        if (!authenticated(request, callback)) return;
        const auto user_id = SharedControllerBase::get_user_id(request);
        for (const auto& feed : rss_.feeds())
            for (const auto& item : rss_.items(feed.url))
                if (item.id == id)
                {
                    const auto source = source_of(item);
                    if (source.empty()) { not_found(callback); return; }
                    if (transfers_by_source(user_id).contains(source))
                    {
                        Json::Value error;
                        error["error"] = "Transfer already added";
                        callback(SharedControllerBase::create_json_response(error, drogon::k409Conflict));
                        return;
                    }
                    // Feed content is not trusted to name files on this server.
                    const auto transfer = tf::application::is_remote_source(source)
                        ? transfers_.create(user_id, source, "") : std::nullopt;
                    if (!transfer)
                    {
                        Json::Value error;
                        error["error"] = "This item cannot be downloaded";
                        callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
                        return;
                    }
                    Json::Value response;
                    response["id"] = transfer->id;
                    callback(SharedControllerBase::create_json_response(response, drogon::k201Created));
                    return;
                }
        not_found(callback);
    }

private:
    persistence::SqliteRssRepository& rss_;
    tf::infrastructure::RssDownloader& downloader_;
    tf::application::TransferService& transfers_;
    tf::application::UserRepository& users_;

    // The user's transfers: source to id
    std::unordered_map<std::string, std::string> transfers_by_source(const std::string& user_id)
    {
        std::unordered_map<std::string, std::string> result;
        for (const auto& transfer : transfers_.list_for_user(user_id)) result.emplace(transfer.source, transfer.id);
        return result;
    }

    static std::string source_of(const tf::domain::RssFeedItem& item)
    {
        return item.enclosure_url.empty() ? item.link : item.enclosure_url;
    }

    // Descriptions often hold HTML, of which only the words are of use here.
    static std::string plain_text(const std::string& html)
    {
        std::string text;
        bool in_tag = false, space = false;
        for (const char c : html)
        {
            if (c == '<') { in_tag = true; space = true; }
            else if (in_tag) in_tag = c != '>';
            else if (c == ' ' || c == '\n' || c == '\r' || c == '\t') space = true;
            else
            {
                if (space && !text.empty()) text += ' ';
                space = false;
                text += c;
            }
        }
        // Inside CDATA, character references are still there.
        return RssFeedParser::decode(text);
    }

    std::string feed_url(const std::string& id)
    {
        for (const auto& feed : rss_.feeds())
            if (std::to_string(feed.id) == id) return feed.url;
        return "";
    }

    static bool authenticated(const drogon::HttpRequestPtr& request,
                              const std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        if (SharedControllerBase::is_authenticated(request)) return true;
        Json::Value error;
        error["error"] = "authentication required";
        callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
        return false;
    }

    static void not_found(const std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        Json::Value error;
        error["error"] = "RSS feed or item not found";
        callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
    }

    static std::string web_link(const std::string& link)
    {
        return tf::application::is_remote_source(link) ? link : "#";
    }

};
} // namespace tf::infrastructure::web