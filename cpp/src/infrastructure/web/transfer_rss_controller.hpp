#pragma once

#include <drogon/HttpController.h>
#include "shared_controller_base.hpp"
#include "../../application/transfer_service.hpp"
#include "../../application/transfer_scheduler.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <unordered_map>

namespace tf::infrastructure::web
{

class TransferRssController : public drogon::HttpController<TransferRssController, false>
{
public:
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(TransferRssController::feed, "/transfers.rss", drogon::Get);
    METHOD_LIST_END

    explicit TransferRssController(tf::application::TransferService& service,
                                   tf::application::TransferScheduler* scheduler = nullptr)
        : service_(service), scheduler_(scheduler) {}

    static std::string escape_xml(const std::string& input)
    {
        std::string output;
        for (unsigned char c : input)
        {
            switch (c)
            {
                case '&': output += "&amp;"; break;
                case '<': output += "&lt;"; break;
                case '>': output += "&gt;"; break;
                case '"': output += "&quot;"; break;
                case '\'': output += "&apos;"; break;
                default:
                    if (c >= 0x20 || c == '\t' || c == '\n' || c == '\r')
                        output += static_cast<char>(c);
            }
        }
        return output;
    }

    static std::string pub_date(std::chrono::system_clock::time_point created)
    {
        const auto timestamp = std::chrono::system_clock::to_time_t(created);
        std::tm utc{};
        gmtime_r(&timestamp, &utc);
        std::ostringstream output;
        output << std::put_time(&utc, "%a, %d %b %Y %H:%M:%S GMT");
        return output.str();
    }

    static std::string render(
        const std::vector<tf::domain::Transfer>& transfers,
        const std::unordered_map<std::string, tf::domain::TransferStats>& stats,
        const std::string& origin)
    {
        std::ostringstream xml;
        xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            << "<rss version=\"2.0\"><channel>"
            << "<title>FetchStation Transfers</title>"
            << "<link>" << escape_xml(origin + "/transfers") << "</link>"
            << "<description>Current FetchStation transfer list</description>";

        for (const auto& transfer : transfers)
        {
            const auto url = origin + "/transfers/" + transfer.id;
            std::ostringstream description;
            description << SharedControllerBase::status_to_string(transfer.status);
            const auto found = stats.find(transfer.id);
            const tf::domain::TransferStats empty_stats{};
            const auto& s = found != stats.end() ? found->second : empty_stats;
            description << ", progress: " << std::fixed << std::setprecision(1)
                        << s.progress << "%, speed: " << std::setprecision(0)
                        << s.download_rate << " B/s, seeds: " << s.num_seeds
                        << ", peers: " << s.num_peers;

            xml << "<item><title>"
                << escape_xml(SharedControllerBase::transfer_name(transfer))
                << "</title><link>" << escape_xml(url)
                << "</link><guid isPermaLink=\"false\">" << escape_xml(transfer.id)
                << "</guid><description>" << escape_xml(description.str())
                << "</description><pubDate>" << pub_date(transfer.created_at)
                << "</pubDate></item>";
        }
        xml << "</channel></rss>";
        return xml.str();
    }

    void feed(const drogon::HttpRequestPtr& request,
              std::function<void(const drogon::HttpResponsePtr&)>&& callback)
    {
        if (!SharedControllerBase::is_authenticated(request))
        {
            Json::Value error;
            error["error"] = "authentication required";
            callback(SharedControllerBase::create_json_response(error, drogon::k401Unauthorized));
            return;
        }

        // Host is used only when it contains a valid authority without URL delimiters.
        // This avoids injecting arbitrary markup or paths into feed links.
        std::string host = request->getHeader("Host");
        if (host.empty() || host.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]") != std::string::npos)
            host = "localhost";
        const std::string scheme = SharedControllerBase::is_https(request) ? "https" : "http";
        const std::string origin = scheme + "://" + host;

        const auto transfers =
            service_.list_for_user(SharedControllerBase::get_user_id(request));
        const auto stats = scheduler_ ? scheduler_->get_all_stats()
            : std::unordered_map<std::string, tf::domain::TransferStats>{};

        auto response = drogon::HttpResponse::newHttpResponse();
        response->addHeader("Content-Type", "application/rss+xml; charset=utf-8");
        response->setBody(render(transfers, stats, origin));
        callback(response);
    }

private:
    tf::application::TransferService& service_;
    tf::application::TransferScheduler* scheduler_;
};

} // namespace tf::infrastructure::web
