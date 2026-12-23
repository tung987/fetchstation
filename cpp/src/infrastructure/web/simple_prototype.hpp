#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "templates.hpp"

namespace tf::infrastructure::web
{

// Simple UI prototype with basic HTML variants
class SimplePrototypeController : public drogon::HttpController<SimplePrototypeController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(SimplePrototypeController::variant_a, "/prototype/a", drogon::Get);
    ADD_METHOD_TO(SimplePrototypeController::variant_b, "/prototype/b", drogon::Get);
    ADD_METHOD_TO(SimplePrototypeController::variant_c, "/prototype/c", drogon::Get);
    METHOD_LIST_END

    void variant_a(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base template engine for prototype variant A
        std::string html = SharedControllerBase::get_template_engine().base_template(
            "Prototype Variant A", 
            TemplateEngine::render("prototypes/card_grid"));

        // Use shared controller base response creation function
        auto response = SharedControllerBase::create_response(html);
        callback(response);
    }

    void variant_b(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base template engine for prototype variant B
        std::string html = SharedControllerBase::get_template_engine().base_template(
            "Prototype Variant B", 
            TemplateEngine::render("prototypes/sidebar"));

        // Use shared controller base response creation function
        auto response = SharedControllerBase::create_response(html);
        callback(response);
    }

    void variant_c(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base template engine for prototype variant C
        std::string html = SharedControllerBase::get_template_engine().base_template(
            "Prototype Variant C", 
            TemplateEngine::render("prototypes/dense_table"));

        // Use shared controller base response creation function
        auto response = SharedControllerBase::create_response(html);
        callback(response);
    }
};

} // namespace tf::infrastructure::web