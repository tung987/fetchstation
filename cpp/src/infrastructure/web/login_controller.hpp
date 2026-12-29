#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"

namespace tf::infrastructure::web
{

class LoginController : public drogon::HttpController<LoginController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(LoginController::login_page, "/login", drogon::Get);
    METHOD_LIST_END

    void login_page(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base for template engine and response creation
        std::string html = SharedControllerBase::get_template_engine().login_template("Enter username", "Enter password");

        auto response = drogon::HttpResponse::newHttpResponse();
        response->setBody(html);
        response->setContentTypeString("text/html; charset=utf-8");
        callback(response);
    }
};

} // namespace tf::infrastructure::web