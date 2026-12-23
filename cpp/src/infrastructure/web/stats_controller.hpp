#pragma once

#include "shared_controller_base.hpp"
#include "../../application/stats_repository.hpp"
#include "../../application/user_repository.hpp"
#include "../../application/transfer_repository.hpp"

#include <drogon/HttpController.h>
#include <string>
#include <functional>

namespace tf::infrastructure::web
{

class StatsController : public drogon::HttpController<StatsController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(StatsController::page, "/stats", drogon::Get);
    ADD_METHOD_TO(StatsController::by_day, "/api/stats/user/{1}/by-day", drogon::Get);
    ADD_METHOD_TO(StatsController::by_month, "/api/stats/user/{1}/by-month", drogon::Get);
    ADD_METHOD_TO(StatsController::by_year, "/api/stats/user/{1}/by-year", drogon::Get);
    ADD_METHOD_TO(StatsController::timeline, "/api/transfers/{1}/timeline", drogon::Get);
ADD_METHOD_TO(StatsController::timeline, "/api/transfers/{1}/charts", drogon::Get);
    ADD_METHOD_TO(StatsController::reset, "/api/stats/reset", drogon::Post);
    METHOD_LIST_END

    StatsController(tf::application::StatsRepository& stats,
                    tf::application::UserRepository& users,
                    tf::application::TransferRepository& transfers)
        : stats_(stats), users_(users), transfers_(transfers) {}

    void page(const drogon::HttpRequestPtr& request,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }

        const auto id = SharedControllerBase::get_user_id(request);
        const auto user = users_.find_by_id(id);

        Json::Value data;
        data["user_id"] = id;
        const auto content = TemplateEngine::render("stats", data);

        callback(SharedControllerBase::create_response(
            TemplateEngine::page_template(
                "FetchStation - Stats",
                content,
                "stats",
                user ? user->username : "",
                extract_csrf_token(request))));
    }

    void by_day(const drogon::HttpRequestPtr& request,
                std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                std::string user_id)
    {
        if (!authorize(request, callback, user_id)) return;

        const auto start = request->getParameter("start");
        const auto end = request->getParameter("end");

        callback(SharedControllerBase::create_json_response(
            stats_.user_totals_by_day(
                user_id,
                start.empty() ? "0000-01-01" : start,
                end.empty() ? "9999-12-31" : end)));
    }

    void by_month(const drogon::HttpRequestPtr& request,
                  std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                  std::string user_id)
    {
        if (!authorize(request, callback, user_id)) return;

        int year = 0;
        try
        {
            const auto parameter = request->getParameter("year");
            std::size_t consumed = 0;
            year = std::stoi(parameter, &consumed);
            if (consumed != parameter.size() || year < 1 || year > 9999)
                throw std::invalid_argument("invalid year");
        }
        catch (...)
        {
            Json::Value error;
            error["error"] = "valid year required";
            callback(SharedControllerBase::create_json_response(
                error, drogon::k400BadRequest));
            return;
        }

        callback(SharedControllerBase::create_json_response(
            stats_.user_totals_by_month(user_id, year)));
    }

    void by_year(const drogon::HttpRequestPtr& request,
                 std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                 std::string user_id)
    {
        if (!authorize(request, callback, user_id)) return;

        callback(SharedControllerBase::create_json_response(
            stats_.user_totals_by_year(user_id)));
    }

    void timeline(const drogon::HttpRequestPtr& request,
                  std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                  std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            fail(callback, drogon::k401Unauthorized);
            return;
        }

        const auto transfer = transfers_.find_by_id(transfer_id);
        if (!transfer)
        {
            fail(callback, drogon::k404NotFound);
            return;
        }

        if (!allowed(
                SharedControllerBase::get_user_id(request),
                transfer->owner_user_id))
        {
            fail(callback, drogon::k403Forbidden);
            return;
        }

        callback(SharedControllerBase::create_json_response(
            stats_.transfer_timeline(transfer_id)));
    }

    void reset(const drogon::HttpRequestPtr& request,
               std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            fail(callback, drogon::k401Unauthorized);
            return;
        }

        const auto requester = SharedControllerBase::get_user_id(request);
        const auto payload = request->getJsonObject();

        const auto user_id = payload && (*payload)["user_id"].isString()
            ? (*payload)["user_id"].asString()
            : requester;

        if (user_id.empty() || !allowed(requester, user_id))
        {
            fail(callback, drogon::k403Forbidden);
            return;
        }

        stats_.reset_user(user_id);

        Json::Value result;
        result["success"] = true;
        callback(SharedControllerBase::create_json_response(result));
    }

private:
    bool allowed(const std::string& requester,
                 const std::string& owner) const
    {
        if (requester == owner) return true;

        const auto user = users_.find_by_id(requester);
        return user && user->role == tf::domain::UserRole::Admin;
    }

    bool authorize(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>& callback,
        const std::string& user_id) const
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            fail(callback, drogon::k401Unauthorized);
            return false;
        }

        if (!allowed(SharedControllerBase::get_user_id(request), user_id))
        {
            fail(callback, drogon::k403Forbidden);
            return false;
        }

        return true;
    }

    static void fail(
        std::function<void(const drogon::HttpResponsePtr&)>& callback,
        drogon::HttpStatusCode code)
    {
        Json::Value error;
        error["error"] = "access denied or resource not found";
        callback(SharedControllerBase::create_json_response(error, code));
    }

    tf::application::StatsRepository& stats_;
    tf::application::UserRepository& users_;
    tf::application::TransferRepository& transfers_;
};

} // namespace tf::infrastructure::web