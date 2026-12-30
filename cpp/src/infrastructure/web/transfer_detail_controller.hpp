#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "templates.hpp"

#include "../../application/transfer_service.hpp"
#include "../../application/user_repository.hpp"
#include "../../domain/transfer.hpp"
#include <ctime>
#include <iomanip>
#include <sstream>

namespace tf::infrastructure::web
{

class TransferDetailController : public drogon::HttpController<TransferDetailController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(TransferDetailController::detail, "/transfers/{1}", drogon::Get);
    METHOD_LIST_END

    TransferDetailController(tf::application::TransferService& transfer_service,
                             tf::application::UserRepository& user_repo,
                             tf::application::TransferScheduler* scheduler = nullptr)
        : transfer_service_(transfer_service), user_repo_(user_repo), scheduler_(scheduler)
    {
    }

    void detail(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            SharedControllerBase::redirect_to_login(request, std::move(callback));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);
        const auto user = user_repo_.find_by_id(user_id);
        const std::string username = user ? user->username : "";
        auto transfer = transfer_service_.find_by_id(transfer_id, user_id);
        if (!transfer.has_value())
        {
            Json::Value error;
            error["error"] = "transfer not found";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }

        const std::string csrf_token = extract_csrf_token(request);

        const std::time_t created_time = std::chrono::system_clock::to_time_t(transfer->created_at);
        std::ostringstream created_date;
        created_date << std::put_time(std::gmtime(&created_time), "%Y-%m-%d %H:%M UTC");

        Json::Value timeline;
        timeline["id"] = transfer->id;
        const std::string html = TemplateEngine::transfer_detail_template(
            transfer->id,
            SharedControllerBase::transfer_name(*transfer, scheduler_),
            transfer->destination,
            scheduler_ && scheduler_->seeding(transfer->id) ? "Seeding" : SharedControllerBase::status_to_string(transfer->status),
            username, csrf_token, created_date.str(), username, transfer->error_message,
            TemplateEngine::render("transfer_timeline", timeline), transfer->source);
        auto response = SharedControllerBase::create_response(html);
        callback(response);
    }

private:
    tf::application::TransferService& transfer_service_;
    tf::application::UserRepository& user_repo_;
    tf::application::TransferScheduler* scheduler_;
};

} // namespace tf::infrastructure::web