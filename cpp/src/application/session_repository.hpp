#pragma once

#include "../domain/session.hpp"

#include <optional>
#include <string>
#include <vector>

namespace tf::application
{

class SessionRepository
{
public:
    virtual ~SessionRepository() = default;

    virtual void save(const tf::domain::Session& session) = 0;
    virtual std::optional<tf::domain::Session> find_by_id(const std::string& id) = 0;
    virtual void remove(const std::string& id) = 0;
    virtual std::vector<tf::domain::Session> list() = 0;
};

} // namespace tf::application