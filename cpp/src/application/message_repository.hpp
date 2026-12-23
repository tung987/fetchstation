#pragma once

#include "../domain/message.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace tf::application
{

class MessageRepository
{
public:
    virtual ~MessageRepository() = default;

    virtual void save(const tf::domain::Message& message) = 0;
    virtual std::optional<tf::domain::Message> find_by_id(const std::string& id) = 0;
    virtual std::vector<tf::domain::Message> list_inbox(const std::string& user_id) = 0;
    virtual std::vector<tf::domain::Message> list_outbox(const std::string& user_id) = 0;
    virtual bool mark_read(const std::string& id) = 0;
    virtual bool delete_message(const std::string& id) = 0;
    virtual std::size_t unread_count(const std::string& user_id) = 0;
};

} // namespace tf::application