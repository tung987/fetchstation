#pragma once

#include "../../application/fetcher_engine.hpp"
#include "../../application/user_cookie_repository.hpp"
#include "worker_engine.hpp"

namespace tf::infrastructure::engines
{

class LibcurlFetcherEngine final : public WorkerEngine<tf::application::FetcherEngine>
{
public:
    explicit LibcurlFetcherEngine(tf::application::EventBus& event_bus,
                                  tf::application::UserCookieRepository* cookies = nullptr)
        : WorkerEngine(event_bus), cookies_(cookies) {}

    ~LibcurlFetcherEngine() override { stop_all(); }

    // Name a downloaded file from its URL.
    static std::string filename_from_url(const std::string& url)
    {
        auto path = url.substr(0, url.find_first_of("?#"));
        if (const auto scheme = path.find("://"); scheme != std::string::npos)
        {
            const auto slash = path.find('/', scheme + 3);
            path = slash == std::string::npos ? "" : path.substr(slash + 1);
        }
        return safe_filename(percent_decode(path.substr(path.rfind('/') + 1)));
    }

protected:
    void run(Job& job) override
    {
        HttpRequest request;
        request.url = job.transfer.source;
        request.public_only = !HttpClient::may_use_local(job.transfer.owner_user_id);
        request.cookies = cookies_for(job.transfer);
        const auto part = partial_path(job.transfer);
        const auto result = HttpClient::download(request, part, job.control);
        // Name the file after the link the user gave, not a redirect target,
        // which is often an opaque storage key.
        auto name = result.suggested_name;
        if (name.empty()) name = filename_from_url(job.transfer.source);
        if (name == "download") name = filename_from_url(result.effective_url);
        finish(job, part, name);
    }

private:
    // The owner's cookies for this host, scoped to the domain they were saved
    // for so that a redirect elsewhere does not receive them.
    std::vector<std::string> cookies_for(const tf::domain::Transfer& transfer)
    {
        std::vector<std::string> lines;
        if (!cookies_ || transfer.owner_user_id.empty()) return lines;
        std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
        char* host = nullptr;
        if (!url || curl_url_set(url.get(), CURLUPART_URL, transfer.source.c_str(), 0) != CURLUE_OK ||
            curl_url_get(url.get(), CURLUPART_HOST, &host, 0) != CURLUE_OK) return lines;
        for (const auto& cookie : cookies_->get_for_domain(transfer.owner_user_id, host))
        {
            const auto line = std::string(host) + "\tTRUE\t/\tFALSE\t0\t" + cookie.name + "\t" + cookie.value;
            if (std::count(line.begin(), line.end(), '\t') == 6 && line.find_first_of("\r\n") == std::string::npos)
                lines.push_back(line);
        }
        curl_free(host);
        return lines;
    }

    tf::application::UserCookieRepository* cookies_;
};

} // namespace tf::infrastructure::engines
