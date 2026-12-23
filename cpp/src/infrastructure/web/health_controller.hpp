#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"

namespace tf::infrastructure::web
{

class HealthController : public drogon::HttpController<HealthController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(HealthController::health, "/health", drogon::Get);
    METHOD_LIST_END

    void health(
        const drogon::HttpRequestPtr&,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        // Use shared controller base response creation function for health endpoint
        auto response = SharedControllerBase::create_response("OK");
        response->setStatusCode(drogon::k200OK);
        callback(response);
    }
};

} // namespace tf::infrastructure::web