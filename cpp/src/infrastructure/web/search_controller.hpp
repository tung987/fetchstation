#pragma once

#include "shared_controller_base.hpp"
#include "../../application/torrent_search_engine.hpp"
#include "../../application/admin_settings.hpp"
#include "../../application/transfer_service.hpp"
#include "../../application/transfer_source.hpp"
#include "../../application/user_repository.hpp"
#include <drogon/HttpController.h>
#include <drogon/utils/Utilities.h>
#include <algorithm>
#include <chrono>
#include <memory>
#include <unordered_set>

namespace tf::infrastructure::web
{

class SearchController : public drogon::HttpController<SearchController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(SearchController::search_page, "/search", drogon::Get);
    ADD_METHOD_TO(SearchController::search_api, "/api/search", drogon::Post);
    ADD_METHOD_TO(SearchController::add_transfer, "/api/search/transfer", drogon::Post);
    METHOD_LIST_END

    SearchController(
        std::vector<std::unique_ptr<tf::application::TorrentSearchEngine>> engines,
        tf::application::TransferService& transfers,
        tf::application::UserRepository& users,
        tf::application::AdminSettings* settings = nullptr)
        : engines_(std::move(engines)), transfers_(transfers),
          users_(users), settings_(settings) {}

    void search_page(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }

        Json::Value data;
        data["engines"] = Json::arrayValue;
        for (const auto* engine : available_engines()) data["engines"].append(engine->name());

        const auto user = users_.find_by_id(
            SharedControllerBase::get_user_id(request));

        callback(SharedControllerBase::create_response(
            TemplateEngine::page_template(
                "FetchStation - Search",
                TemplateEngine::render("search", data),
                "search",
                user ? user->username : "",
                extract_csrf_token(request))));
    }

    void search_api(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authenticated(request, callback)) return;

        const auto body = request->getJsonObject();
        if (!body || !(*body)["query"].isString() ||
            (*body)["query"].asString().empty() ||
            (*body)["query"].asString().size() > 200 ||
            !(*body)["engines"].isArray())
        {
            error(callback, drogon::k400BadRequest, "Invalid search request");
            return;
        }

        std::unordered_set<std::string> selected;
        for (const auto& name : (*body)["engines"])
        {
            if (name.isString()) selected.insert(name.asString());
        }

        std::vector<tf::application::SearchResult> results;
        Json::Value failures(Json::arrayValue);

        for (auto* engine : available_engines())
        {
            if (!selected.contains(engine->name())) continue;
            try
            {
                auto found = engine->search((*body)["query"].asString());
                results.insert(results.end(), found.begin(), found.end());
            }
            catch (const tf::application::SearchProblem& problem)
            {
                failures.append(engine->name() + " (" + problem.what() + ")");
            }
            catch (const std::exception&)
            {
                failures.append(engine->name());
            }
        }

        std::stable_sort(results.begin(), results.end(),
            [](const auto& a, const auto& b) {
                return a.seeds > b.seeds;
            });

        // Results without a number of seeds come last, but must not all be cut off.
        const auto unknown = std::find_if(results.begin(), results.end(), [](const auto& result) { return result.seeds < 0; });
        const auto known = unknown - results.begin();
        const auto room = 50 - std::min<std::ptrdiff_t>(20, results.end() - unknown);
        if (known > room) results.erase(results.begin() + room, unknown);

        Json::Value response;
        response["results"] = Json::arrayValue;
        response["failed_engines"] = failures;

        for (const auto& result : results)
        {
            if (response["results"].size() >= 50) break;

            Json::Value item;
            item["name"] = result.name;
            item["magnet_or_download_url"] = result.magnet_or_download_url;
            item["size"] = Json::Int64(result.size);
            item["seeds"] = result.seeds < 0 ? Json::Value() : Json::Value(result.seeds);
            item["peers"] = result.peers < 0 ? Json::Value() : Json::Value(result.peers);
            item["engine_name"] = result.engine_name;
            response["results"].append(item);
        }

        callback(SharedControllerBase::create_json_response(response));
    }

    void add_transfer(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!authenticated(request, callback)) return;

        const auto body = request->getJsonObject();
        if (!body || !(*body)["url"].isString())
        {
            error(callback, drogon::k400BadRequest, "Invalid URL");
            return;
        }

        const auto url = (*body)["url"].asString();
        if (url.size() > 8192 ||
            !(url.starts_with("magnet:?xt=urn:btih:") ||
              url.starts_with("https://") ||
              url.starts_with("http://")))
        {
            error(callback, drogon::k400BadRequest,
                  "Unsupported transfer URL");
            return;
        }

        const auto source = tf::application::as_torrent_source(url);
        const auto user_id = SharedControllerBase::get_user_id(request);
        for (const auto& existing : transfers_.list_for_user(user_id))
        {
            if (existing.source == source)
            {
                error(callback, drogon::k409Conflict,
                      "Transfer already added");
                return;
            }
        }

        const auto transfer = transfers_.create(user_id, source, "");
        if (!transfer)
        {
            error(callback, drogon::k500InternalServerError, "The default destination is not usable");
            return;
        }

        Json::Value response;
        response["id"] = transfer->id;
        callback(SharedControllerBase::create_json_response(
            response, drogon::k201Created));
    }

private:
    std::vector<std::unique_ptr<tf::application::TorrentSearchEngine>> engines_;
    tf::application::TransferService& transfers_;
    tf::application::UserRepository& users_;
    tf::application::AdminSettings* settings_{nullptr};

    std::vector<tf::application::TorrentSearchEngine*> available_engines() const
    {
        std::vector<tf::application::TorrentSearchEngine*> available;
        if (!settings_)
        {
            for (const auto& engine : engines_) available.push_back(engine.get());
            return available;
        }

        const auto config = settings_->get("search");
        const auto& enabled = config["enabled_engines"];
        const auto& order = config["engine_order"];
        std::unordered_set<std::string> permitted;
        for (const auto& name : enabled)
            if (name.isString()) permitted.insert(name.asString());

        std::unordered_set<std::string> seen;
        const auto append = [&](const std::string& wanted) {
            if (!permitted.contains(wanted) || !seen.insert(wanted).second) return;
            for (const auto& engine : engines_)
                if (engine->name() == wanted)
                {
                    if (engine->ready()) available.push_back(engine.get());
                    break;
                }
        };
        for (const auto& name : order)
            if (name.isString()) append(name.asString());
        for (const auto& engine : engines_) append(engine->name());
        return available;
    }

    static bool authenticated(
        const drogon::HttpRequestPtr& request,
        const std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        if (SharedControllerBase::is_authenticated(request)) return true;
        error(callback, drogon::k401Unauthorized, "Authentication required");
        return false;
    }

    static void error(
        const std::function<void(const drogon::HttpResponsePtr&)>& callback,
        drogon::HttpStatusCode code,
        const std::string& message)
    {
        Json::Value body;
        body["error"] = message;
        callback(SharedControllerBase::create_json_response(body, code));
    }
};

} // namespace tf::infrastructure::web