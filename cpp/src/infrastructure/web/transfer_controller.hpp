#pragma once

#include <drogon/HttpController.h>
#include <drogon/MultiPart.h>
#include "shared_controller_base.hpp"
#include "../persistence/sqlite_maintenance.hpp"
#include "../../application/file_checksum_service.hpp"
#include "../http_client.hpp"

#include "../../application/activity_logger.hpp"
#include "../../application/transfer_service.hpp"
#include "../../application/transfer_scheduler.hpp"
#include "../../application/transfer_logger.hpp"
#include "../../application/download_path.hpp"
#include "../../application/transfer_profile_repository.hpp"
#include "../../application/transfer_source.hpp"
#include "../../domain/transfer.hpp"

#include <fstream>
#include <filesystem>
#include <random>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace tf::infrastructure::web
{

class TransferController : public drogon::HttpController<TransferController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(TransferController::list_transfers, "/api/transfers", drogon::Get);
    ADD_METHOD_TO(TransferController::history, "/api/transfers/history", drogon::Get);
    ADD_METHOD_TO(TransferController::create_transfer, "/api/transfers", drogon::Post);
    ADD_METHOD_TO(TransferController::upload_torrent, "/api/transfers/upload", drogon::Post);
    ADD_METHOD_TO(TransferController::download_metadata, "/api/transfers/{1}/metadata", drogon::Get);
    ADD_METHOD_TO(TransferController::all_transfer_stats, "/api/transfers/stats", drogon::Get);
    ADD_METHOD_TO(TransferController::get_transfer_stats, "/api/transfers/{1}/stats", drogon::Get);
    ADD_METHOD_TO(TransferController::get_checksums, "/api/transfers/{1}/checksums", drogon::Get);
    ADD_METHOD_TO(TransferController::start_checksums, "/api/transfers/{1}/checksums", drogon::Post);
    ADD_METHOD_TO(TransferController::get_transfer_files, "/api/transfers/{1}/files", drogon::Get);
ADD_METHOD_TO(TransferController::get_transfer_hosts, "/api/transfers/{1}/hosts", drogon::Get);
ADD_METHOD_TO(TransferController::get_transfer_scrape, "/api/transfers/{1}/scrape", drogon::Get);
    ADD_METHOD_TO(TransferController::get_transfer_log, "/api/transfers/{1}/log", drogon::Get);
    ADD_METHOD_TO(TransferController::get_transfer_settings, "/api/transfers/{1}/settings", drogon::Get);
    ADD_METHOD_TO(TransferController::save_transfer_settings, "/api/transfers/{1}/settings", drogon::Post);
    ADD_METHOD_TO(TransferController::get_transfer, "/api/transfers/{1}", drogon::Get);
    ADD_METHOD_TO(TransferController::delete_transfer, "/api/transfers/{1}", drogon::Delete);
    ADD_METHOD_TO(TransferController::reorder_transfer, "/api/transfers/{1}/reorder", drogon::Post);
    ADD_METHOD_TO(TransferController::pause_transfer, "/api/transfers/{1}/pause", drogon::Post);
    ADD_METHOD_TO(TransferController::resume_transfer, "/api/transfers/{1}/resume", drogon::Post);
    ADD_METHOD_TO(TransferController::cancel_transfer, "/api/transfers/{1}/cancel", drogon::Post);
    ADD_METHOD_TO(TransferController::dequeue_transfer, "/api/transfers/{1}/dequeue", drogon::Post);
    ADD_METHOD_TO(TransferController::force_stop_transfer, "/api/transfers/{1}/force-stop", drogon::Post);
    ADD_METHOD_TO(TransferController::restart_transfer, "/api/transfers/{1}/restart", drogon::Post);
    ADD_METHOD_TO(TransferController::delete_transfer_post, "/api/transfers/{1}/delete", drogon::Post);
    ADD_METHOD_TO(TransferController::wipe_transfer, "/api/transfers/{1}/wipe", drogon::Post);
    ADD_METHOD_TO(TransferController::set_file_priority, "/api/transfers/{1}/files/priority", drogon::Post);
    ADD_METHOD_TO(TransferController::clear_failed, "/api/transfers/history/clear-failed", drogon::Post);
    METHOD_LIST_END

    explicit TransferController(tf::application::TransferService& transfer_service,
                                std::string upload_dir = "/var/lib/fetchstation/uploads",
                                tf::application::TransferScheduler* scheduler = nullptr,
                                tf::application::ActivityLogger* activity_logger = nullptr,
                                tf::application::TransferLogger* transfer_logger = nullptr,
                                tf::infrastructure::persistence::SqliteMaintenance* maintenance = nullptr,
                                tf::application::FileChecksumService* checksum_service = nullptr)
        : transfer_service_(transfer_service),
          activity_logger_(activity_logger),
          upload_dir_(std::move(upload_dir)),
          scheduler_(scheduler),
          transfer_logger_(transfer_logger),
          maintenance_(maintenance), checksum_service_(checksum_service)
    {
    }

    // Lets users name .torrent files inside the download folder, and apply
    // their transfer profiles.
    void configure(std::filesystem::path download_root,
                   tf::application::TransferProfileRepository* profiles = nullptr)
    {
        download_root_ = std::move(download_root);
        profiles_ = profiles;
    }

    static Json::Value stats_json(const tf::domain::TransferStats& s)
    {
        Json::Value body;
        body["progress"] = s.progress;
        body["total_bytes"] = Json::Int64(s.total_bytes);
        body["downloaded_bytes"] = Json::Int64(s.downloaded_bytes);
        body["uploaded_bytes"] = Json::Int64(s.uploaded_bytes);
        body["download_rate"] = s.download_rate;
        body["upload_rate"] = s.upload_rate;
        body["num_seeds"] = s.num_seeds;
        body["num_peers"] = s.num_peers;
        body["eta_seconds"] = s.eta_seconds;
        body["state"] = s.state;
        return body;
    }

    void get_transfer_stats(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }
        auto transfer = transfer_service_.find_by_id(
            transfer_id, SharedControllerBase::get_user_id(request));
        if (!transfer)
        {
            Json::Value error;
            error["error"] = "transfer not found";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }
        auto stats = scheduler_ ? scheduler_->get_stats(transfer_id) : std::nullopt;
        if (!stats)
        {
            Json::Value error;
            error["error"] = "stats unavailable";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }
        callback(SharedControllerBase::create_json_response(stats_json(*stats)));
    }

    bool authorize_detail_request(const drogon::HttpRequestPtr& request,
                                  const std::string& id,
                                  const std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        Json::Value error;
        if (!SharedControllerBase::is_authenticated(request))
        {
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return false;
        }
        if (!transfer_service_.find_by_id(id, SharedControllerBase::get_user_id(request)))
        {
            error["error"] = "transfer not found";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return false;
        }
        return true;
    }

    void get_transfer_hosts(const drogon::HttpRequestPtr& request,
                        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                        std::string id)
{
    if (!authorize_detail_request(request, id, callback)) return;
    Json::Value body(Json::arrayValue);
    if (scheduler_)
        for (const auto& peer : scheduler_->get_hosts(id))
        {
            Json::Value item;
            item["ip"] = peer.ip;
            item["client"] = peer.client;
            item["download_rate"] = peer.download_rate;
            item["upload_rate"] = peer.upload_rate;
            item["progress"] = peer.progress;
            item["flags"] = peer.flags;
            body.append(item);
        }
    callback(SharedControllerBase::create_json_response(body));
}

void get_transfer_scrape(const drogon::HttpRequestPtr& request,
                         std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                         std::string id)
{
    if (!authorize_detail_request(request, id, callback)) return;
    const auto scrape = scheduler_ ? scheduler_->get_scrape(id) : tf::application::TorrentScrape{};
    Json::Value body;
    body["complete"] = scrape.complete;
    body["downloaded"] = scrape.downloaded;
    body["incomplete"] = scrape.incomplete;
    body["tracker_url"] = scrape.tracker_url;
    callback(SharedControllerBase::create_json_response(body));
}

void get_transfer_files(const drogon::HttpRequestPtr& request,
                            std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                            std::string id)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        Json::Value body;
        body["files"] = Json::Value(Json::arrayValue);
        if (scheduler_)
        {
            int file_index = 0;
            for (const auto& file : scheduler_->get_files(id))
            {
                Json::Value item;
                item["file_index"] = file_index++;
                item["name"] = file.name;
                item["size"] = Json::Int64(file.size);
                item["progress"] = file.progress;
                item["priority"] = file.priority;
                body["files"].append(item);
            }
        }
        callback(SharedControllerBase::create_json_response(body));
    }

    // What is known of the checksums. A POST calculates those that are not.
    void get_checksums(const drogon::HttpRequestPtr& request,
                       std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                       std::string id)
    {
        checksums(request, callback, id, false);
    }

    void start_checksums(const drogon::HttpRequestPtr& request,
                         std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                         std::string id)
    {
        checksums(request, callback, id, true);
    }

    void checksums(const drogon::HttpRequestPtr& request,
                   const std::function<void(const drogon::HttpResponsePtr&)>& callback,
                   const std::string& id, bool start)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        Json::Value body;
        body["files"] = Json::Value(Json::arrayValue);
        const auto transfer = transfer_service_.find_by_id(id, SharedControllerBase::get_user_id(request));
        if (transfer->status != tf::domain::TransferStatus::Completed) {
            body["error"] = "Checksums are available once the download is complete.";
            callback(SharedControllerBase::create_json_response(body, drogon::k409Conflict));
            return;
        }
        if (!checksum_service_) {
            body["error"] = "Checksum service unavailable";
            callback(SharedControllerBase::create_json_response(body, drogon::k503ServiceUnavailable));
            return;
        }
        try {
            const auto files = completed_files(*transfer);
            if (start)
                for (const auto& [path, name] : files) checksum_service_->request(id, path, name);
            for (const auto& [path, name] : files) {
                const auto result = checksum_service_->state(id, path, name);
                Json::Value item;
                item["name"] = name;
                item["state"] = result.state;
                item["size"] = Json::Int64(result.checksum.size);
                if (result.state == "working") item["read"] = Json::Int64(result.read);
                if (result.state == "done") {
                    item["md5"] = result.checksum.md5;
                    item["sha1"] = result.checksum.sha1;
                    item["sha256"] = result.checksum.sha256;
                }
                body["files"].append(item);
            }
        } catch (const std::exception& error) {
            body["files"] = Json::Value(Json::arrayValue);
            body["error"] = error.what();
            callback(SharedControllerBase::create_json_response(body, drogon::k409Conflict));
            return;
        }
        callback(SharedControllerBase::create_json_response(body));
    }

    // The files of a completed transfer with their names, also those that are gone
    std::vector<std::pair<std::filesystem::path, std::string>> completed_files(const tf::domain::Transfer& transfer)
    {
        const std::filesystem::path destination(transfer.destination);
        const std::filesystem::path output(transfer.output_path);
        std::vector<std::pair<std::filesystem::path, std::string>> files;
        if (!output.empty()) {
            if (std::filesystem::is_directory(std::filesystem::symlink_status(output)))
            {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(output))
                    if (std::filesystem::is_regular_file(entry.symlink_status()))
                        files.emplace_back(entry.path(), entry.path().lexically_relative(output).string());
            }
            else files.emplace_back(output, output.filename().string());
        } else if (std::filesystem::is_regular_file(destination)) {
            files.emplace_back(destination, destination.filename().string());
        } else if (std::filesystem::is_directory(destination) && scheduler_) {
            const auto base = std::filesystem::weakly_canonical(destination);
            for (const auto& file : scheduler_->get_files(transfer.id)) {
                const auto path = std::filesystem::weakly_canonical(base / file.name);
                const auto relative = path.lexically_relative(base);
                if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
                    throw std::runtime_error("Invalid transfer file path");
                files.emplace_back(path, file.name);
            }
        }
        return files;
    }

    void get_transfer_log(const drogon::HttpRequestPtr& request,
                          std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                          std::string id)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        Json::Value body;
        body["lines"] = Json::Value(Json::arrayValue);
        if (transfer_logger_)
            for (const auto& line : transfer_logger_->last_lines(id))
                body["lines"].append(line);
        callback(SharedControllerBase::create_json_response(body));
    }

    void get_transfer_settings(const drogon::HttpRequestPtr& request,
                               std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                               std::string id)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        tf::application::TransferSettings settings;
        if (scheduler_) settings = scheduler_->get_settings(id);
        else
        {
            std::lock_guard<std::mutex> lock(detail_mutex_);
            if (const auto it = transfer_settings_.find(id); it != transfer_settings_.end()) settings = it->second;
        }
        callback(SharedControllerBase::create_json_response(settings_json(settings)));
    }

    void save_transfer_settings(const drogon::HttpRequestPtr& request,
                                std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                                std::string id)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        auto body = request->getJsonObject();
        if (!body || !(*body)["max_download_rate"].isNumeric() ||
            !(*body)["max_upload_rate"].isNumeric() ||
            !(*body)["max_connections"].isIntegral() ||
            !(*body)["completion_activity"].isString() ||
            (*body)["max_download_rate"].asDouble() < 0 ||
            (*body)["max_upload_rate"].asDouble() < 0 ||
            (*body)["max_connections"].asInt64() < 0 ||
            (*body)["max_connections"].asInt64() > 65535 ||
            (*body)["max_download_rate"].asDouble() > 1e15 ||
            (*body)["max_upload_rate"].asDouble() > 1e15 ||
            (body->isMember("seed_ratio_limit") &&
             (!(*body)["seed_ratio_limit"].isNumeric() || (*body)["seed_ratio_limit"].asDouble() < 0)) ||
            !tf::application::valid_completion_activity((*body)["completion_activity"].asString()))
        {
            Json::Value error;
            error["error"] = "invalid settings";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }
        tf::application::TransferSettings settings;
        settings.max_download_rate = static_cast<std::int64_t>((*body)["max_download_rate"].asDouble());
        settings.max_upload_rate = static_cast<std::int64_t>((*body)["max_upload_rate"].asDouble());
        settings.max_connections = (*body)["max_connections"].asInt();
        settings.seed_ratio_limit = body->get("seed_ratio_limit", 0.0).asDouble();
        settings.completion_activity = (*body)["completion_activity"].asString();
        if (scheduler_) scheduler_->save_settings(id, settings);
        else
        {
            std::lock_guard<std::mutex> lock(detail_mutex_);
            transfer_settings_[id] = settings;
        }
        log_action(request, "transfer.settings_changed", id);
        callback(SharedControllerBase::create_json_response(settings_json(settings)));
    }

    void record_transfer_event(const tf::domain::TransferEvent& event)
    {
        static const char* names[] = {"Created", "Queued", "Started", "ProgressUpdated", "Paused", "Resumed", "Completed", "Failed", "Removed"};
        auto index = static_cast<std::size_t>(event.type);
        if (index >= sizeof(names) / sizeof(names[0])) return;
        Json::Value item;
        item["type"] = names[index];
        item["timestamp"] = std::to_string(std::chrono::duration_cast<std::chrono::seconds>(event.occurred_at.time_since_epoch()).count());
        std::lock_guard<std::mutex> lock(detail_mutex_);
        auto& events = transfer_events_[event.transfer_id];
        events.push_back(item);
        if (events.size() > 200) events.erase(events.begin());
    }

    void all_transfer_stats(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }
        Json::Value body(Json::objectValue);
        if (scheduler_)
        {
            const auto user_id = SharedControllerBase::get_user_id(request);
            for (const auto& transfer : transfer_service_.list_for_user(user_id))
            {
                auto stats = scheduler_->get_stats(transfer.id);
                if (stats) body[transfer.id] = stats_json(*stats);
            }
        }
        callback(SharedControllerBase::create_json_response(body));
    }

    void history(const drogon::HttpRequestPtr& request,
                 std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }
        auto transfers = transfer_service_.list_for_user(SharedControllerBase::get_user_id(request));
        std::sort(transfers.begin(), transfers.end(), [](const auto& a, const auto& b) {
            return a.completed_at > b.completed_at;
        });
        Json::Value body(Json::arrayValue);
        for (const auto& transfer : transfers)
        {
            if (transfer.status != tf::domain::TransferStatus::Completed &&
                transfer.status != tf::domain::TransferStatus::Failed) continue;
            Json::Value item;
            item["id"] = transfer.id;
            item["sort_order"] = transfer.sort_order;
            item["source"] = transfer.source;
            item["destination"] = transfer.destination;
            item["status"] = SharedControllerBase::status_to_string(transfer.status);
            item["created_at"] = Json::Int64(std::chrono::duration_cast<std::chrono::milliseconds>(transfer.created_at.time_since_epoch()).count());
            item["completed_at"] = Json::Int64(std::chrono::duration_cast<std::chrono::milliseconds>(transfer.completed_at.time_since_epoch()).count());
            item["total_bytes"] = Json::Int64(transfer.total_bytes);
            body.append(item);
        }
        callback(SharedControllerBase::create_json_response(body));
    }

    void reorder_transfer(const drogon::HttpRequestPtr& request,
                          std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                          std::string id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }
        const auto body = request->getJsonObject();
        if (!body || !(*body)["after_id"].isString() || id == (*body)["after_id"].asString())
        {
            Json::Value error;
            error["error"] = "invalid after_id";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }
        const auto owner = SharedControllerBase::get_user_id(request);
        if (!transfer_service_.reorder(id, (*body)["after_id"].asString(), owner))
        {
            Json::Value error;
            error["error"] = "transfer or anchor not found";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }
        Json::Value result(Json::arrayValue);
        for (const auto& transfer : transfer_service_.list_for_user(owner))
            result.append(transfer.id);
        callback(SharedControllerBase::create_json_response(result));
    }

    void list_transfers(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);
        auto transfers = transfer_service_.list_for_user(user_id);

        Json::Value body(Json::arrayValue);
        for (const auto& transfer : transfers)
        {
            if (transfer.status == tf::domain::TransferStatus::Completed ||
                transfer.status == tf::domain::TransferStatus::Failed) continue;
            Json::Value item;
            item["id"] = transfer.id;
            item["name"] = SharedControllerBase::transfer_name(transfer, scheduler_);
            item["source"] = transfer.source;
            item["destination"] = transfer.destination;
            item["status"] = SharedControllerBase::status_to_string(transfer.status);
            body.append(item);
        }

        callback(SharedControllerBase::create_json_response(body));
    }

    void create_transfer(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        if (maintenance_ && maintenance_->locked())
        {
            Json::Value error;
            error["error"] = "Transfers are locked for maintenance";
            callback(SharedControllerBase::create_json_response(error, drogon::k503ServiceUnavailable));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);

        auto body = request->getJsonObject();
        if (!body || !body->isMember("source") || !body->isMember("destination"))
        {
            Json::Value error;
            error["error"] = "invalid request";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }

        const auto& fields = *body;
        if (!fields["source"].isString() || !fields["destination"].isString() ||
            (fields.isMember("profile_id") && !fields["profile_id"].isString()))
        {
            respond_error(callback, drogon::k400BadRequest, "invalid request");
            return;
        }
        const std::string source = trim(fields["source"].asString());
        if (!source_allowed(user_id, source))
        {
            respond_error(callback, drogon::k400BadRequest,
                "source must be a magnet, http, ftp or eD2k link, or a .torrent or .nzb file in the download folder");
            return;
        }
        // Asked for from the history: a finished torrent stops seeding to be downloaded again.
        if (const auto same = fields["again"] == true && scheduler_ ? scheduler_->same_torrent(source) : std::nullopt;
            same && same->owner_user_id == user_id && same->status == tf::domain::TransferStatus::Completed)
            scheduler_->cancel(same->id);
        if (refuse_same_torrent(user_id, source, callback)) return;
        std::string destination = fields["destination"].asString();
        tf::application::TransferSettings settings;
        if (!apply_profile(user_id, fields.get("profile_id", "").asString(), destination, settings))
        {
            respond_error(callback, drogon::k400BadRequest, "transfer profile not found");
            return;
        }

        auto transfer = transfer_service_.create(user_id, source, destination, settings);
        if (!transfer.has_value())
        {
            Json::Value error;
            error["error"] = "destination must be inside the download folder";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }

        if (transfer_logger_) transfer_logger_->append(transfer->id, "Created");
        Json::Value response_body;
        response_body["id"] = transfer->id;
        response_body["source"] = transfer->source;
        response_body["destination"] = transfer->destination;
        response_body["status"] = SharedControllerBase::status_to_string(transfer->status);

        log_action(request, "transfer.created", transfer->id);
        auto response = SharedControllerBase::create_json_response(response_body, drogon::k201Created);
        callback(response);
    }

    void get_transfer(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);
        auto transfer = transfer_service_.find_by_id(transfer_id, user_id);
        if (!transfer.has_value())
        {
            Json::Value error;
            error["error"] = "transfer not found";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }

        Json::Value body;
        body["id"] = transfer->id;
        body["source"] = transfer->source;
        body["destination"] = transfer->destination;
        body["status"] = SharedControllerBase::status_to_string(transfer->status);
        body["error_message"] = transfer->error_message;

        callback(SharedControllerBase::create_json_response(body));
    }

    void delete_transfer(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }
        bool ok = transfer_service_.delete_transfer(transfer_id, SharedControllerBase::get_user_id(request));
        if (ok) log_action(request, "transfer.deleted", transfer_id);
        Json::Value body;
        body["success"] = ok;
        body["id"] = transfer_id;
        if (!ok) body["error"] = "transfer not found";
        callback(SharedControllerBase::create_json_response(body, ok ? drogon::k200OK : drogon::k404NotFound));
    }

    void pause_transfer(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);
        bool ok = transfer_service_.pause(transfer_id, user_id);
        if (ok) log_action(request, "transfer.paused", transfer_id);

        Json::Value body;
        body["id"] = transfer_id;
        body["status"] = ok ? "Paused" : "Failed";
        body["success"] = ok;

        auto status = ok ? drogon::k200OK : drogon::k409Conflict;
        callback(SharedControllerBase::create_json_response(body, status));
    }

    void resume_transfer(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);
        bool ok = transfer_service_.resume(transfer_id, user_id);
        if (ok) log_action(request, "transfer.resumed", transfer_id);

        Json::Value body;
        body["id"] = transfer_id;
        const auto updated = ok ? transfer_service_.find_by_id(transfer_id, user_id) : std::nullopt;
        body["status"] = !ok ? "Failed" : updated ? SharedControllerBase::status_to_string(updated->status) : "Running";
        body["success"] = ok;

        auto status = ok ? drogon::k200OK : drogon::k409Conflict;
        callback(SharedControllerBase::create_json_response(body, status));
    }

    void cancel_transfer(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string transfer_id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);
        bool ok = transfer_service_.cancel(transfer_id, user_id);
        if (ok) log_action(request, "transfer.cancelled", transfer_id);

        Json::Value body;
        body["id"] = transfer_id;
        body["status"] = ok ? "Failed" : "Failed";
        body["success"] = ok;

        auto status = ok ? drogon::k200OK : drogon::k409Conflict;
        callback(SharedControllerBase::create_json_response(body, status));
    }

    void action_response(const drogon::HttpRequestPtr& request,
                         std::function<void(const drogon::HttpResponsePtr&)>&& callback,
                         const std::string& id, const std::string& action)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        const auto owner = SharedControllerBase::get_user_id(request);
        bool ok = action == "dequeue" ? transfer_service_.dequeue(id, owner)
                : action == "force-stop" ? transfer_service_.force_stop(id, owner)
                : transfer_service_.restart(id, owner);
        Json::Value body;
        body["id"] = id;
        body["success"] = ok;
        if (ok)
        {
            const auto updated = transfer_service_.find_by_id(id, owner);
            body["status"] = updated ? SharedControllerBase::status_to_string(updated->status) : "Queued";
            if (updated) body["error_message"] = updated->error_message;
        }
        else body["error"] = "action unavailable";
        callback(SharedControllerBase::create_json_response(body, ok ? drogon::k200OK : drogon::k409Conflict));
    }

    void dequeue_transfer(const drogon::HttpRequestPtr& request,
                          std::function<void(const drogon::HttpResponsePtr&)>&& callback, std::string id)
    { action_response(request, std::move(callback), id, "dequeue"); }

    void force_stop_transfer(const drogon::HttpRequestPtr& request,
                             std::function<void(const drogon::HttpResponsePtr&)>&& callback, std::string id)
    { action_response(request, std::move(callback), id, "force-stop"); }

    void restart_transfer(const drogon::HttpRequestPtr& request,
                          std::function<void(const drogon::HttpResponsePtr&)>&& callback, std::string id)
    { action_response(request, std::move(callback), id, "restart"); }

    void delete_transfer_post(const drogon::HttpRequestPtr& request,
                              std::function<void(const drogon::HttpResponsePtr&)>&& callback, std::string id)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        const auto keep = request->getParameter("keep_data");
        if (keep != "true" && keep != "false")
        {
            Json::Value error;
            error["error"] = "keep_data must be true or false";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }
        if (keep == "false" && !transfer_service_.remove_data(id, SharedControllerBase::get_user_id(request)))
        {
            Json::Value error;
            error["error"] = "The downloaded files could not be identified safely, so they were not removed.";
            callback(SharedControllerBase::create_json_response(error, drogon::k409Conflict));
            return;
        }
        delete_transfer(request, std::move(callback), id);
    }

    void wipe_transfer(const drogon::HttpRequestPtr& request,
                       std::function<void(const drogon::HttpResponsePtr&)>&& callback, std::string id)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        if (!transfer_service_.remove_data(id, SharedControllerBase::get_user_id(request)))
        {
            Json::Value error;
            error["error"] = "The downloaded files could not be identified safely, so they were not removed.";
            callback(SharedControllerBase::create_json_response(error, drogon::k409Conflict));
            return;
        }
        action_response(request, std::move(callback), id, "restart");
    }

    void set_file_priority(const drogon::HttpRequestPtr& request,
                           std::function<void(const drogon::HttpResponsePtr&)>&& callback, std::string id)
    {
        if (!authorize_detail_request(request, id, callback)) return;
        const auto body = request->getJsonObject();
        if (!body || !(*body)["file_index"].isInt() || !(*body)["priority"].isInt() ||
            (*body)["file_index"].asInt() < 0 ||
            ((*body)["priority"].asInt() != 0 && (*body)["priority"].asInt() != 4 && (*body)["priority"].asInt() != 7))
        {
            Json::Value error;
            error["error"] = "invalid file index or priority";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }
        const bool ok = scheduler_ && scheduler_->set_file_priority(id, (*body)["file_index"].asInt(), (*body)["priority"].asInt());
        Json::Value response;
        response["success"] = ok;
        response["id"] = id;
        if (!ok) response["error"] = "torrent file unavailable";
        callback(SharedControllerBase::create_json_response(response, ok ? drogon::k200OK : drogon::k409Conflict));
    }

    void download_metadata(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback,
        std::string id)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        const auto transfer = transfer_service_.find_by_id(
            id, SharedControllerBase::get_user_id(request));
        if (!transfer)
        {
            Json::Value error;
            error["error"] = "transfer not found";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }

        const auto& source = transfer->source;
        if (source.starts_with("magnet:"))
        {
            Json::Value error;
            error["error"] = "Torrent metadata is unavailable for magnet transfers";
            callback(SharedControllerBase::create_json_response(error, drogon::k409Conflict));
            return;
        }

        const std::filesystem::path path(source);
        if (path.extension() != ".torrent" || !std::filesystem::is_regular_file(path))
        {
            Json::Value error;
            error["error"] = "torrent metadata file unavailable";
            callback(SharedControllerBase::create_json_response(error, drogon::k404NotFound));
            return;
        }

        auto response = drogon::HttpResponse::newFileResponse(path.string());
        response->setContentTypeCode(drogon::CT_APPLICATION_OCTET_STREAM);
        std::string filename = path.filename().string();
        std::replace_if(filename.begin(), filename.end(), [](unsigned char c) {
            return c == 34 || c == 92 || c == 13 || c == 10 || c < 32;
        }, '_');
        response->addHeader("Content-Disposition",
                            std::string("attachment; filename=") + filename);
        callback(response);
    }

    // Upload a .torrent or .nzb file and create a transfer from it.
    // Accepts multipart/form-data with field "torrent_file" (the .torrent file)
    // and optional field "destination" (download directory).
    void upload_torrent(
        const drogon::HttpRequestPtr& request,
        std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        if (maintenance_ && maintenance_->locked())
        {
            Json::Value error;
            error["error"] = "Transfers are locked for maintenance";
            callback(SharedControllerBase::create_json_response(error, drogon::k503ServiceUnavailable));
            return;
        }

        const std::string user_id = SharedControllerBase::get_user_id(request);

        // Parse the multipart request using Drogon's MultiPartParser
        drogon::MultiPartParser parser;
        int parse_result = parser.parse(request);
        if (parse_result != 0)
        {
            Json::Value error;
            error["error"] = "multipart parse failed";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }

        // Get the uploaded file
        const auto& files = parser.getFiles();
        if (files.empty())
        {
            Json::Value error;
            error["error"] = "no file uploaded";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }

        // Find the torrent file (try "torrent_file" field name first, then any)
        const drogon::HttpFile* torrent_file = nullptr;
        for (const auto& file : files)
        {
            if (file.getItemName() == "torrent_file")
            {
                torrent_file = &file;
                break;
            }
        }
        if (!torrent_file) torrent_file = &files[0];  // Fallback to first file

        // Get destination from form parameters
        std::string destination;
        const auto& params = parser.getParameters();
        auto it_dest = params.find("destination");
        if (it_dest != params.end() && !it_dest->second.empty())
        {
            destination = it_dest->second;
        }
        tf::application::TransferSettings settings;
        const auto profile = params.find("profile_id");
        if (profile != params.end() && !apply_profile(user_id, profile->second, destination, settings))
        {
            respond_error(callback, drogon::k400BadRequest, "transfer profile not found");
            return;
        }

        // Generate a unique filename for the stored torrent
        const std::string original = torrent_file->getFileName();
        std::string extension = std::filesystem::path(original).extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const bool nzb = extension == ".nzb";

        std::random_device device;
        std::mt19937 generator(device());
        std::uniform_int_distribution<int> distribution(0, 25);
        constexpr const char* charset = "abcdefghijklmnopqrstuvwxyz0123456789";
        std::string unique_name;
        for (int i = 0; i < 16; ++i)
        {
            unique_name += charset[distribution(generator)];
        }
        // The name of an NZB file tells what it is, unlike that of a torrent, which has its own.
        if (nzb) unique_name = "nzb-" + unique_name + "-" + tf::infrastructure::safe_filename(std::filesystem::path(original).stem().string()) + ".nzb";
        else unique_name += ".torrent";

        // Ensure upload directory exists
        std::error_code directory_error;
        std::filesystem::create_directories(upload_dir_, directory_error);

        std::string dest_file_path = upload_dir_ + "/" + unique_name;

        // Save the uploaded file to our uploads directory
        int save_result = torrent_file->saveAs(dest_file_path);
        if (save_result != 0)
        {
            // Fallback: write from memory
            const char* data = torrent_file->fileData();
            size_t len = torrent_file->fileLength();
            std::ofstream out(dest_file_path, std::ios::binary);
            if (!out.is_open())
            {
                Json::Value error;
                error["error"] = "failed to store uploaded file";
                callback(SharedControllerBase::create_json_response(error, drogon::k500InternalServerError));
                return;
            }
            out.write(data, len);
            out.close();
        }

        if (refuse_same_torrent(user_id, dest_file_path, callback))
        {
            std::error_code ignored;
            std::filesystem::remove(dest_file_path, ignored);
            return;
        }

        // Create the transfer with the stored file path as source
        auto transfer = transfer_service_.create(user_id, dest_file_path, destination, settings);
        if (!transfer.has_value())
        {
            Json::Value error;
            std::error_code ignored;
            std::filesystem::remove(dest_file_path, ignored);
            error["error"] = "destination must be inside the download folder";
            callback(SharedControllerBase::create_json_response(error, drogon::k400BadRequest));
            return;
        }

        Json::Value response_body;
        response_body["id"] = transfer->id;
        response_body["source"] = transfer->source;
        response_body["destination"] = transfer->destination;
        response_body["status"] = SharedControllerBase::status_to_string(transfer->status);
        if (transfer_logger_) transfer_logger_->append(transfer->id, "Created");
        response_body["filename"] = unique_name;

        log_action(request, "transfer.uploaded", transfer->id);
        auto response = SharedControllerBase::create_json_response(response_body, drogon::k201Created);
        callback(response);
    }

    // Removes the user's failed transfers from the history. Finished files stay.
    void clear_failed(const drogon::HttpRequestPtr& request,
                      std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            respond_error(callback, drogon::k401Unauthorized, "authentication required");
            return;
        }
        const auto user_id = SharedControllerBase::get_user_id(request);
        int removed = 0;
        for (const auto& transfer : transfer_service_.list_for_user(user_id))
        {
            if (transfer.status != tf::domain::TransferStatus::Failed) continue;
            // It may have been started again in the meantime
            const auto current = transfer_service_.find_by_id(transfer.id, user_id);
            if (!current || current->status != tf::domain::TransferStatus::Failed) continue;
            if (!transfer_service_.delete_transfer(transfer.id, user_id)) continue;
            log_action(request, "transfer.deleted", transfer.id);
            ++removed;
        }
        Json::Value body;
        body["removed"] = removed;
        callback(SharedControllerBase::create_json_response(body));
    }

private:
    bool refuse_same_torrent(const std::string& user_id, const std::string& source,
                             const std::function<void(const drogon::HttpResponsePtr&)>& callback)
    {
        const auto same = scheduler_ ? scheduler_->same_torrent(source) : std::nullopt;
        if (!same) return false;
        Json::Value body;
        body["duplicate"] = true;  // Nothing went wrong, so pages do not show it as an error
        const bool finished = same->status == tf::domain::TransferStatus::Completed;
        body["error"] = same->owner_user_id != user_id ? "already added by another user"
                        : finished ? "already downloaded and still seeding" : "already in the transfer list";
        callback(SharedControllerBase::create_json_response(body, drogon::k409Conflict));
        return true;
    }

    static void respond_error(const std::function<void(const drogon::HttpResponsePtr&)>& callback,
                              drogon::HttpStatusCode status, const std::string& message)
    {
        Json::Value error;
        error["error"] = message;
        callback(SharedControllerBase::create_json_response(error, status));
    }

    static std::string trim(const std::string& text)
    {
        const auto first = text.find_first_not_of(" \t\r\n");
        return first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    }

    static Json::Value settings_json(const tf::application::TransferSettings& settings)
    {
        Json::Value body;
        body["max_download_rate"] = Json::Int64(settings.max_download_rate);
        body["max_upload_rate"] = Json::Int64(settings.max_upload_rate);
        body["max_connections"] = settings.max_connections;
        body["seed_ratio_limit"] = settings.seed_ratio_limit;
        body["completion_activity"] = settings.completion_activity;
        return body;
    }

    // A path on this server would let a user read files that are not theirs,
    // so only torrents they can already reach are accepted.
    bool source_allowed(const std::string& user_id, const std::string& source)
    {
        if (tf::application::is_remote_source(source)) return true;
        if (!source.ends_with(".torrent") && !source.ends_with(".nzb")) return false;
        for (const auto& transfer : transfer_service_.list_for_user(user_id))
            if (transfer.source == source) return true;
        if (download_root_.empty() || !source.starts_with('/')) return false;
        const auto resolved = tf::application::resolve_download_path(download_root_, source);
        return resolved && *resolved == source;
    }

    // An explicit destination takes precedence over the profile's.
    bool apply_profile(const std::string& user_id, const std::string& id, std::string& destination,
                       tf::application::TransferSettings& settings)
    {
        if (id.empty()) return true;
        const auto profile = profiles_ ? profiles_->find_by_id(id) : std::nullopt;
        if (!profile || profile->user_id != user_id) return false;
        if (destination.empty()) destination = profile->destination;
        settings.max_download_rate = profile->max_download_rate;
        settings.max_upload_rate = profile->max_upload_rate;
        settings.max_connections = profile->max_connections;
        settings.seed_ratio_limit = profile->seed_ratio_limit;
        return true;
    }

    std::filesystem::path download_root_;
    tf::application::TransferProfileRepository* profiles_{};
    void log_action(const drogon::HttpRequestPtr& request, const std::string& action,
                    const std::string& detail)
    {
        if (activity_logger_)
            activity_logger_->log(SharedControllerBase::get_user_id(request), action,
                                  detail, request->peerAddr().toIp());
    }

    tf::application::ActivityLogger* activity_logger_{};
    std::mutex detail_mutex_;
    std::unordered_map<std::string, tf::application::TransferSettings> transfer_settings_;  // Without a scheduler
    std::unordered_map<std::string, std::vector<Json::Value>> transfer_events_;
    tf::application::TransferService& transfer_service_;
    std::string upload_dir_;
    tf::application::TransferScheduler* scheduler_;
    tf::application::TransferLogger* transfer_logger_{};
    tf::infrastructure::persistence::SqliteMaintenance* maintenance_{};
    tf::application::FileChecksumService* checksum_service_{};
};

} // namespace tf::infrastructure::web
