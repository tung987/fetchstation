#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "templates.hpp"

#include "../../application/transfer_service.hpp"
#include "../../domain/transfer.hpp"

namespace tf::infrastructure::web
{

// UI Prototype: Three distinct dashboard variants for design exploration.
// Variant A: Minimalist card grid (current default)
// Variant B: Sidebar navigation with dense table
// Variant C: Full-width timeline/list layout
class UiPrototypeController : public drogon::HttpController<UiPrototypeController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(UiPrototypeController::dashboard_variant_a, "/prototype/dashboard-a", drogon::Get);
    ADD_METHOD_TO(UiPrototypeController::dashboard_variant_b, "/prototype/dashboard-b", drogon::Get);
    ADD_METHOD_TO(UiPrototypeController::dashboard_variant_c, "/prototype/dashboard-c", drogon::Get);
    METHOD_LIST_END

    explicit UiPrototypeController(tf::application::TransferService& transfer_service)
        : transfer_service_(transfer_service)
    {
    }

    // Variant A: Minimalist card grid layout
    void dashboard_variant_a(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto transfers = transfer_service_.list_for_user("demo-user");

        std::vector<std::string> ids, sources, dests, statuses;
        for (const auto& t : transfers)
        {
            ids.push_back(t.id);
            sources.push_back(t.source);
            dests.push_back(t.destination);
            statuses.push_back(SharedControllerBase::status_to_string(t.status));
        }

        std::string html = SharedControllerBase::get_template_engine().dashboard_template(
            ids, sources, dests, statuses);

        callback(SharedControllerBase::create_response(html));
    }

    // Variant B: Sidebar navigation with dense table layout
    void dashboard_variant_b(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto transfers = transfer_service_.list_for_user("demo-user");

        Json::Value data;
        data["transfers"] = rows(transfers);
        std::string html = SharedControllerBase::get_template_engine().base_template(
            "FetchStation — Sidebar Layout", TemplateEngine::render("prototypes/dashboard_sidebar", data));

        callback(SharedControllerBase::create_response(html));
    }

    // Variant C: Full-width timeline/list layout
    void dashboard_variant_c(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        auto transfers = transfer_service_.list_for_user("demo-user");

        Json::Value data;
        data["transfers"] = rows(transfers);
        std::string html = SharedControllerBase::get_template_engine().base_template(
            "FetchStation — Timeline Layout", TemplateEngine::render("prototypes/dashboard_timeline", data));

        callback(SharedControllerBase::create_response(html));
    }

private:
    tf::application::TransferService& transfer_service_;

    static Json::Value rows(const std::vector<tf::domain::Transfer>& transfers)
    {
        Json::Value result(Json::arrayValue);
        for (const auto& transfer : transfers)
        {
            Json::Value row;
            row["id"] = transfer.id;
            row["source"] = transfer.source;
            row["destination"] = transfer.destination;
            row["status"] = SharedControllerBase::status_to_string(transfer.status);
            row["status_class"] = lower(row["status"].asString());
            result.append(row);
        }
        return result;
    }

    static std::string lower(const std::string& s)
    {
        std::string result = s;
        for (auto& c : result) c = static_cast<char>(std::tolower(c));
        return result;
    }
};

} // namespace tf::infrastructure::web