#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace tf::application
{

// A user's overrides for one transfer. Zero means the server default.
struct TransferSettings
{
    std::int64_t max_download_rate{0};  // bytes per second
    std::int64_t max_upload_rate{0};    // bytes per second
    int max_connections{0};
    double seed_ratio_limit{0};
    std::string completion_activity{"none"};  // none, stop_seeding or remove
};

inline bool valid_completion_activity(const std::string& value)
{
    return value == "none" || value == "stop_seeding" || value == "remove";
}

class TransferSettingsRepository
{
public:
    virtual ~TransferSettingsRepository() = default;
    virtual std::optional<TransferSettings> find(const std::string& transfer_id) = 0;
    virtual void save(const std::string& transfer_id, const TransferSettings& settings) = 0;
    virtual void remove(const std::string& transfer_id) = 0;
};

} // namespace tf::application
