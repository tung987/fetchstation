#pragma once

#include <drogon/drogon.h>
#include "shared_controller_base.hpp"
#include "static_assets.hpp"

namespace tf::infrastructure::web
{

// Controller for the style sheet, page script and logo
class StaticAssetController : public drogon::HttpController<StaticAssetController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(StaticAssetController::serve_css_asset, "/css/style.css", drogon::Get);
    ADD_METHOD_TO(StaticAssetController::serve_sse_client_asset, "/js/sse-client.js", drogon::Get);
    ADD_METHOD_TO(StaticAssetController::serve_logo, "/img/logo.svg", drogon::Get);
    ADD_METHOD_TO(StaticAssetController::serve_icon, "/img/icon.svg", drogon::Get);
    ADD_METHOD_TO(StaticAssetController::serve_phone_icon, "/img/icon.png", drogon::Get);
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

    void serve_logo(const drogon::HttpRequestPtr&, std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        image(callback, "logo.svg", "image/svg+xml");
    }

    // Simpler, for the small size of a browser tab
    void serve_icon(const drogon::HttpRequestPtr&, std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        image(callback, "icon.svg", "image/svg+xml");
    }

    // For the home screen of phones, which take no SVG
    void serve_phone_icon(const drogon::HttpRequestPtr&, std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        image(callback, "icon.png", "image/png");
    }

private:
    static void image(const std::function<void(const drogon::HttpResponsePtr&)>& callback, const std::string& name, const std::string& type)
    {
        auto response = SharedControllerBase::create_response(StaticAssetServer{}.serve_image(name));
        response->setContentTypeString(type);
        response->addHeader("Cache-Control", "public, max-age=86400");
        callback(response);
    }
};

} // namespace tf::infrastructure::web