#pragma once

#include <drogon/HttpController.h>
#include <drogon/utils/Utilities.h>
#include "shared_controller_base.hpp"
#include "../../application/message_repository.hpp"
#include "../../application/user_repository.hpp"
#include <chrono>

namespace tf::infrastructure::web
{

class MessageController : public drogon::HttpController<MessageController, false>
{
public:
    using Callback = std::function<void(const drogon::HttpResponsePtr&)>;
    METHOD_LIST_BEGIN
    ADD_METHOD_TO(MessageController::send, "/api/messages", drogon::Post);
    ADD_METHOD_TO(MessageController::inbox_api, "/api/messages/inbox", drogon::Get);
    ADD_METHOD_TO(MessageController::outbox_api, "/api/messages/outbox", drogon::Get);
    ADD_METHOD_TO(MessageController::unread_api, "/api/messages/unread", drogon::Get);
    ADD_METHOD_TO(MessageController::mark_read, "/api/messages/{1}/read", drogon::Put);
    ADD_METHOD_TO(MessageController::remove, "/api/messages/{1}", drogon::Delete);
    ADD_METHOD_TO(MessageController::inbox_page, "/messages", drogon::Get);
    ADD_METHOD_TO(MessageController::outbox_page, "/messages/sent", drogon::Get);
    ADD_METHOD_TO(MessageController::detail_page, "/messages/{1}", drogon::Get);
    METHOD_LIST_END

    MessageController(tf::application::MessageRepository& messages,
                      tf::application::UserRepository& users)
        : messages_(messages), users_(users) {}

    static Json::Value json(const tf::domain::Message& message)
    {
        Json::Value value;
        value["id"] = message.id;
        value["sender_id"] = message.sender_id;
        value["recipient_id"] = message.recipient_id;
        value["subject"] = message.subject;
        value["body"] = message.body;
        value["read"] = message.read;
        value["created_at"] = Json::Int64(message.created_at);
        return value;
    }

    void send(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        if (!authorized(req, cb)) return;
        const auto data = req->getJsonObject();
        if (!data || !(*data)["recipient_id"].isString() ||
            !(*data)["subject"].isString() || !(*data)["body"].isString() ||
            (*data)["recipient_id"].asString().empty())
        {
            cb(error("Invalid message", drogon::k400BadRequest));
            return;
        }
        const auto recipient = (*data)["recipient_id"].asString();
        if (!users_.find_by_id(recipient))
        {
            cb(error("Recipient not found", drogon::k404NotFound));
            return;
        }
        tf::domain::Message message;
        message.id = drogon::utils::getUuid();
        message.sender_id = SharedControllerBase::get_user_id(req);
        message.recipient_id = recipient;
        message.subject = (*data)["subject"].asString();
        message.body = (*data)["body"].asString();
        message.created_at = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        messages_.save(message);
        cb(SharedControllerBase::create_json_response(json(message), drogon::k201Created));
    }

    void inbox_api(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        if (!authorized(req, cb)) return;
        respond_list(messages_.list_inbox(SharedControllerBase::get_user_id(req)), cb);
    }

    void outbox_api(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        if (!authorized(req, cb)) return;
        respond_list(messages_.list_outbox(SharedControllerBase::get_user_id(req)), cb);
    }

    void unread_api(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        if (!authorized(req, cb)) return;
        Json::Value value;
        value["count"] = Json::UInt64(messages_.unread_count(SharedControllerBase::get_user_id(req)));
        cb(SharedControllerBase::create_json_response(value));
    }

    void mark_read(const drogon::HttpRequestPtr& req, Callback&& cb, std::string id)
    {
        if (!authorized(req, cb)) return;
        auto message = messages_.find_by_id(id);
        if (!message || message->recipient_id != SharedControllerBase::get_user_id(req))
        {
            cb(error("Message not found", drogon::k404NotFound));
            return;
        }
        messages_.mark_read(id);
        Json::Value result;
        result["read"] = true;
        cb(SharedControllerBase::create_json_response(result));
    }

    void remove(const drogon::HttpRequestPtr& req, Callback&& cb, std::string id)
    {
        if (!authorized(req, cb)) return;
        auto message = messages_.find_by_id(id);
        if (!message || message->recipient_id != SharedControllerBase::get_user_id(req))
        {
            cb(error("Message not found", drogon::k404NotFound));
            return;
        }
        messages_.delete_message(id);
        Json::Value result;
        result["deleted"] = true;
        cb(SharedControllerBase::create_json_response(result));
    }

    void inbox_page(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        list_page(req, std::move(cb), false);
    }

    void outbox_page(const drogon::HttpRequestPtr& req, Callback&& cb)
    {
        list_page(req, std::move(cb), true);
    }

    void detail_page(const drogon::HttpRequestPtr& req, Callback&& cb, std::string id)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            SharedControllerBase::redirect_to_login(req, std::move(cb));
            return;
        }
        const auto user_id = SharedControllerBase::get_user_id(req);
        auto message = messages_.find_by_id(id);
        if (!message || (message->sender_id != user_id && message->recipient_id != user_id))
        {
            cb(error("Message not found", drogon::k404NotFound));
            return;
        }
        if (message->recipient_id == user_id)
            messages_.mark_read(id);
        const bool received = message->recipient_id == user_id;
        const auto other = received ? message->sender_id : message->recipient_id;
        const auto reply_subject = message->subject.starts_with("Re: ") ? message->subject : "Re: " + message->subject;
        const auto person = username(other);
        Json::Value data;
        data["id"] = message->id;
        data["received"] = received;
        data["person"] = person;
        data["initial"] = first(person, 1);
        data["subject"] = subject_of(*message);
        data["body"] = message->body;
        data["time"] = SharedControllerBase::format_time(message->created_at / 1000);
        data["reply_to"] = drogon::utils::urlEncodeComponent(other);
        data["reply_subject"] = drogon::utils::urlEncodeComponent(reply_subject);
        cb(SharedControllerBase::create_response(TemplateEngine::page_template(
            "Message", TemplateEngine::render("message", data), "messages", username(user_id), extract_csrf_token(req))));
    }

private:
    static drogon::HttpResponsePtr error(const std::string& text, drogon::HttpStatusCode status)
    {
        Json::Value result;
        result["error"] = text;
        return SharedControllerBase::create_json_response(result, status);
    }

    static bool authorized(const drogon::HttpRequestPtr& req, Callback& cb)
    {
        if (SharedControllerBase::is_authenticated(req)) return true;
        cb(error("Authentication required", drogon::k401Unauthorized));
        return false;
    }

    std::string username(const std::string& id)
    {
        const auto user = users_.find_by_id(id);
        return user ? user->username : "Deleted user";
    }

    static std::string subject_of(const tf::domain::Message& message)
    {
        return message.subject.empty() ? "(no subject)" : message.subject;
    }

    // The first characters of a UTF-8 text, never cutting one in half
    static std::string first(const std::string& text, std::size_t bytes)
    {
        if (text.size() <= bytes) return text;
        while (bytes < text.size() && (static_cast<unsigned char>(text[bytes]) & 0xC0) == 0x80) ++bytes;
        return text.substr(0, bytes);
    }

    static std::string preview(const std::string& body)
    {
        const auto start = first(body, 140);
        return start.size() < body.size() ? start + "…" : start;
    }

    static void respond_list(const std::vector<tf::domain::Message>& messages, Callback& cb)
    {
        Json::Value result(Json::arrayValue);
        for (const auto& message : messages) result.append(json(message));
        cb(SharedControllerBase::create_json_response(result));
    }

    void list_page(const drogon::HttpRequestPtr& req, Callback&& cb, bool sent)
    {
        if (!SharedControllerBase::is_authenticated(req))
        {
            SharedControllerBase::redirect_to_login(req, std::move(cb));
            return;
        }
        const auto user_id = SharedControllerBase::get_user_id(req);
        const auto messages = sent ? messages_.list_outbox(user_id) : messages_.list_inbox(user_id);
        const auto selected = req->getParameter("recipient");
        Json::Value data;
        data["sent"] = sent;
        data["new_subject"] = req->getParameter("subject");
        data["recipients"] = Json::arrayValue;
        for (const auto& user : users_.list_all())
        {
            if (user.id == user_id) continue;
            Json::Value option;
            option["id"] = user.id;
            option["username"] = user.username;
            option["selected"] = selected == user.id;
            data["recipients"].append(option);
        }
        data["composing"] = !selected.empty() && !data["recipients"].empty();
        data["has_messages"] = !messages.empty();
        data["messages"] = Json::arrayValue;
        int unread = 0;
        for (const auto& message : messages)
        {
            const auto person = username(sent ? message.recipient_id : message.sender_id);
            const bool is_new = !sent && !message.read;
            unread += is_new;
            Json::Value row;
            row["id"] = message.id;
            row["person"] = person;
            row["initial"] = first(person, 1);
            row["is_new"] = is_new;
            row["read"] = message.read;
            row["subject"] = subject_of(message);
            row["preview"] = preview(message.body);
            row["time"] = SharedControllerBase::format_time(message.created_at / 1000);
            data["messages"].append(row);
        }
        data["unread"] = unread;
        cb(SharedControllerBase::create_response(TemplateEngine::page_template(
            sent ? "Sent messages" : "Inbox", TemplateEngine::render("messages", data), "messages",
            username(user_id), extract_csrf_token(req))));
    }

    tf::application::MessageRepository& messages_;
    tf::application::UserRepository& users_;
};

} // namespace tf::infrastructure::web