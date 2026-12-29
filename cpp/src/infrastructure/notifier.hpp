#pragma once

#include "http_client.hpp"

#include <curl/curl.h>
#include <json/json.h>

#include <atomic>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace tf::infrastructure
{

// Tells people about events through Telegram, WhatsApp, Discord, ntfy, a webhook
// and email.
// Messages are sent by a thread of its own, so that a slow or unreachable
// service never holds up the transfers.
class Notifier
{
public:
    struct Settings
    {
        std::string telegram_token, telegram_chat;
        std::string ntfy_url, ntfy_token;  // The address includes the topic
        std::string webhook_url;
        std::string discord_url;  // Of a webhook of a Discord channel
        // WhatsApp Cloud API. Without a template, WhatsApp only delivers within 24
        // hours after the recipient last wrote to the sending number.
        std::string whatsapp_token, whatsapp_phone_id, whatsapp_to, whatsapp_template, whatsapp_language;
        std::string smtp_url, smtp_user, smtp_password, email_from, email_to;
    };
    struct Message
    {
        std::string event, title, text;
    };
    // The name of each service that is set up, with its error or an empty text.
    using Results = std::vector<std::pair<std::string, std::string>>;

    explicit Notifier(std::string telegram_api = "https://api.telegram.org",
                      std::string whatsapp_api = "https://graph.facebook.com/v23.0")
        : telegram_api_(std::move(telegram_api)), whatsapp_api_(std::move(whatsapp_api)), thread_([this] { run(); }) {}

    ~Notifier()
    {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    Notifier(const Notifier&) = delete;
    Notifier& operator=(const Notifier&) = delete;

    void configure(Settings settings)
    {
        std::lock_guard lock(mutex_);
        settings_ = std::move(settings);
    }

    // `done` is called from the notifier's thread, also if nothing is set up.
    void send(Message message, std::function<void(const Results&)> done = {})
    {
        {
            std::lock_guard lock(mutex_);
            // Rather lose messages than fill the memory while a service is down.
            if (queue_.size() >= kMaxWaiting && !done) return;
            queue_.push_back({std::move(message), std::move(done)});
        }
        wake_.notify_one();
    }

private:
    static constexpr std::size_t kMaxWaiting = 200;
    static constexpr long kTimeoutSeconds = 20;
    struct Job { Message message; std::function<void(const Results&)> done; };

    void run()
    {
        while (true)
        {
            Job job;
            Settings settings;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
                if (stop_) return;
                job = std::move(queue_.front());
                queue_.pop_front();
                settings = settings_;
            }
            const auto results = deliver(settings, job.message);
            // Only the service and the reason: addresses can contain secrets.
            for (const auto& [service, error] : results)
                if (!error.empty() && !stop_) std::cerr << "Notification by " << service << ": " << error << '\n';
            if (job.done) job.done(results);
        }
    }

    Results deliver(const Settings& settings, const Message& message)
    {
        Results results;
        const auto attempt = [&](const char* service, const auto& work) {
            try { work(); results.emplace_back(service, ""); }
            catch (const std::exception& error) { results.emplace_back(service, error.what()); }
        };
        if (!settings.telegram_token.empty() && !settings.telegram_chat.empty())
            attempt("Telegram", [&] {
                Json::Value body;
                body["chat_id"] = settings.telegram_chat;
                body["text"] = message.title + "\n" + message.text;
                post(telegram_api_ + "/bot" + settings.telegram_token + "/sendMessage", write(body), {"Content-Type: application/json"});
            });
        if (!settings.whatsapp_token.empty() && !settings.whatsapp_phone_id.empty() && !settings.whatsapp_to.empty())
            attempt("WhatsApp", [&] {
                post(whatsapp_api_ + "/" + settings.whatsapp_phone_id + "/messages", write(whatsapp_body(settings, message)),
                     {"Content-Type: application/json", "Authorization: Bearer " + settings.whatsapp_token});
            });
        if (!settings.discord_url.empty())
            attempt("Discord", [&] {
                Json::Value body;
                body["content"] = shorten(message.title + "\n" + message.text, 2000);
                body["allowed_mentions"]["parse"] = Json::arrayValue;  // A file named "@everyone" must not call everyone
                post(settings.discord_url, write(body), {"Content-Type: application/json"});
            });
        if (!settings.ntfy_url.empty())
            attempt("ntfy", [&] {
                std::vector<std::string> headers{"Title: " + message.title};
                if (!settings.ntfy_token.empty()) headers.push_back("Authorization: Bearer " + settings.ntfy_token);
                post(settings.ntfy_url, message.text, headers);
            });
        if (!settings.webhook_url.empty())
            attempt("webhook", [&] {
                Json::Value body;
                body["event"] = message.event;
                body["title"] = message.title;
                body["message"] = message.text;
                body["text"] = body["content"] = message.title + "\n" + message.text;  // Read by Slack and Discord
                post(settings.webhook_url, write(body), {"Content-Type: application/json"});
            });
        if (!settings.smtp_url.empty() && !settings.email_to.empty())
            attempt("email", [&] { mail(settings, message); });
        return results;
    }

    static Json::Value whatsapp_body(const Settings& settings, const Message& message)
    {
        Json::Value body;
        body["messaging_product"] = "whatsapp";
        body["to"] = settings.whatsapp_to;
        if (settings.whatsapp_template.empty())
        {
            body["type"] = "text";
            body["text"]["body"] = shorten(message.title + "\n" + message.text, 4096);
            return body;
        }
        body["type"] = "template";
        auto& used = body["template"];
        used["name"] = settings.whatsapp_template;
        used["language"]["code"] = settings.whatsapp_language.empty() ? "en" : settings.whatsapp_language;
        Json::Value values;
        values["type"] = "body";
        for (const auto& text : {message.title, message.text})
        {
            Json::Value value;
            value["type"] = "text";
            // Values of templates cannot be empty or have line breaks.
            value["text"] = text.empty() ? "-" : shorten(one_line(text), 500);
            values["parameters"].append(value);
        }
        used["components"].append(values);
        return body;
    }

    // Cuts at a whole UTF-8 character. Limits count characters, so bytes are safe.
    static std::string shorten(std::string text, std::size_t limit)
    {
        if (text.size() <= limit) return text;
        auto end = limit - 3;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
        return text.substr(0, end) + "...";
    }

    static std::string write(const Json::Value& value)
    {
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        return Json::writeString(writer, value);
    }

    void post(const std::string& url, const std::string& body, std::vector<std::string> headers)
    {
        HttpRequest request;
        request.url = url;
        request.post_body = body;
        request.headers = std::move(headers);
        HttpClient::fetch(request, stop_, 1024 * 1024, kTimeoutSeconds);
    }

    static std::string one_line(std::string text)
    {
        for (auto& c : text) if (c == '\r' || c == '\n') c = ' ';
        return text;
    }

    void mail(const Settings& settings, const Message& message)
    {
        const auto from = one_line(settings.email_from.empty() ? settings.email_to : settings.email_from);
        const auto to = one_line(settings.email_to);
        char date[64]{};
        const auto now = std::time(nullptr);
        std::tm utc{};
        ::gmtime_r(&now, &utc);
        std::strftime(date, sizeof date, "%a, %d %b %Y %H:%M:%S +0000", &utc);
        std::string body;
        for (const char c : message.text) { if (c == '\n') body += '\r'; body += c; }
        struct Upload { std::string text; std::size_t sent{0}; } upload{
            "Date: " + std::string(date) + "\r\nFrom: " + from + "\r\nTo: " + to + "\r\nSubject: " + one_line(message.title) +
            "\r\nMIME-Version: 1.0\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n" + body + "\r\n"};

        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> easy(curl_easy_init(), curl_easy_cleanup);
        std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> recipients(curl_slist_append(nullptr, to.c_str()), curl_slist_free_all);
        if (!easy || !recipients) throw std::runtime_error("Cannot initialise curl");
        auto* handle = easy.get();
        curl_easy_setopt(handle, CURLOPT_URL, settings.smtp_url.c_str());
        curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, "smtp,smtps");
        curl_easy_setopt(handle, CURLOPT_MAIL_FROM, from.c_str());
        curl_easy_setopt(handle, CURLOPT_MAIL_RCPT, recipients.get());
        // A password is only ever sent through an encrypted connection.
        curl_easy_setopt(handle, CURLOPT_USE_SSL, static_cast<long>(settings.smtp_user.empty() ? CURLUSESSL_TRY : CURLUSESSL_ALL));
        if (!settings.smtp_user.empty())
        {
            curl_easy_setopt(handle, CURLOPT_USERNAME, settings.smtp_user.c_str());
            curl_easy_setopt(handle, CURLOPT_PASSWORD, settings.smtp_password.c_str());
        }
        curl_easy_setopt(handle, CURLOPT_UPLOAD, 1L);
        curl_easy_setopt(handle, CURLOPT_READDATA, &upload);
        curl_easy_setopt(handle, CURLOPT_READFUNCTION, +[](char* target, std::size_t size, std::size_t count, void* user) -> std::size_t {
            auto& data = *static_cast<Upload*>(user);
            const auto length = std::min(size * count, data.text.size() - data.sent);
            data.text.copy(target, length, data.sent);
            data.sent += length;
            return length;
        });
        curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(handle, CURLOPT_TIMEOUT, kTimeoutSeconds);
        curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(handle, CURLOPT_XFERINFODATA, &stop_);
        curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, +[](void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            return *static_cast<std::atomic<bool>*>(user) ? 1 : 0;
        });
        if (const auto code = curl_easy_perform(handle); code != CURLE_OK) throw std::runtime_error(curl_easy_strerror(code));
    }

    const std::string telegram_api_, whatsapp_api_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> queue_;
    Settings settings_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace tf::infrastructure
