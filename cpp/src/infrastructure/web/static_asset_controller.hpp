#pragma once

#include <drogon/drogon.h>
#include "shared_controller_base.hpp"
#include "static_assets.hpp"

namespace tf::infrastructure::web
{

// Controller for serving static CSS and JS assets
class StaticAssetController : public drogon::HttpController<StaticAssetController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(StaticAssetController::serve_css_asset, "/css/style.css", drogon::Get);
    ADD_METHOD_TO(StaticAssetController::serve_sse_client_asset, "/js/sse-client.js", drogon::Get);
    METHOD_LIST_END

    void serve_css_asset(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base response creation function for CSS asset serving
        auto response = SharedControllerBase::create_response(tf::infrastructure::web::StaticAssetServer{}.serve_css());
        response->setContentTypeString("text/css; charset=utf-8");
        callback(response);
    }

    void serve_sse_client_asset(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base response creation function for SSE client asset serving
        auto response = SharedControllerBase::create_response(tf::infrastructure::web::StaticAssetServer{}.serve_sse_client());
        response->setContentTypeString("application/javascript; charset=utf-8");
        callback(response);
    }
};

} // namespace tf::infrastructure::web