#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace tf::domain
{

enum class TransferStatus
{
    Queued,
    Running,
    Paused,
    Completed,
    Failed
};

struct Transfer
{
    std::string id;
    std::string owner_user_id;
    std::string source;
    std::string destination;
    TransferStatus status{TransferStatus::Queued};
    std::chrono::system_clock::time_point created_at{};
    std::chrono::system_clock::time_point completed_at{};
    int64_t total_bytes{0};
    std::string error_message;
    int sort_order{0};
    std::string output_path;  // File written by the engine, once complete
};

// Limits applied to one transfer. Zero means unlimited.
struct TransferLimits
{
    int64_t max_download_rate{0};  // bytes per second
    int64_t max_upload_rate{0};    // bytes per second
    int max_connections{0};
    double seed_ratio_limit{0};
    bool seed_on_complete{true};
};

struct TransferStats
{
    double progress{0.0};
    int64_t total_bytes{0};
    int64_t downloaded_bytes{0};
    int64_t uploaded_bytes{0};
    double download_rate{0.0};
    double upload_rate{0.0};
    int num_seeds{0};
    int num_peers{0};
    double eta_seconds{-1.0};
    std::string state;
};

} // namespace tf::domain