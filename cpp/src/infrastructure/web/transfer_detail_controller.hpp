#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "dashboard_controller.hpp"
#include "templates.hpp"
#include "transfer_controller.hpp"

#include "../../application/transfer_service.hpp"
#include "../../application/user_repository.hpp"
#include "../../domain/transfer.hpp"
#include <filesystem>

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
                             tf::application::TransferScheduler* scheduler = nullptr,
                             std::filesystem::path download_root = {})
        : transfer_service_(transfer_service), user_repo_(user_repo), scheduler_(scheduler),
          download_root_(std::move(download_root))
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

        const auto name = SharedControllerBase::transfer_name(*transfer, scheduler_);

        // Finished transfers have no statistics any more, but their size is stored.
        Json::Value stats(Json::objectValue);
        if (const auto live = scheduler_ ? scheduler_->get_stats(transfer->id) : std::nullopt)
            stats = TransferController::stats_json(*live);
        else if (transfer->status == tf::domain::TransferStatus::Completed)
        {
            stats["progress"] = 1.0;
            stats["total_bytes"] = Json::Int64(transfer->total_bytes);
            stats["downloaded_bytes"] = Json::Int64(transfer->total_bytes);
            stats["state"] = "completed";
        }
        const std::string html = TemplateEngine::transfer_detail_template(
            transfer->id, name, transfer->source,
            scheduler_ && scheduler_->seeding(transfer->id) ? "Seeding" : SharedControllerBase::status_to_string(transfer->status),
            DashboardController::details_of(download_root_, *transfer, name), username, csrf_token, transfer->error_message,
            DashboardController::folder_link(download_root_, *transfer), HtmlTemplates::script_json(stats));
        auto response = SharedControllerBase::create_response(html);
        callback(response);
    }

private:
    tf::application::TransferService& transfer_service_;
    tf::application::UserRepository& user_repo_;
    tf::application::TransferScheduler* scheduler_;
    std::filesystem::path download_root_;
};

} // namespace tf::infrastructure::web