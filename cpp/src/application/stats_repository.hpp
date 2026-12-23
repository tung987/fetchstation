#pragma once

#include "../domain/transfer.hpp"
#include <json/json.h>
#include <cstdint>
#include <string>

namespace tf::application
{

// Historical snapshots are cumulative transfer counters. Aggregation must
// account for counter resets and must not sum repeated cumulative snapshots.
class StatsRepository
{
public:
    virtual ~StatsRepository() = default;

    virtual void record_snapshot(const std::string& transfer_id,
                                 const std::string& user_id,
                                 int64_t timestamp,
                                 const tf::domain::TransferStats& stats) = 0;
    virtual void prune_before(int64_t timestamp) = 0;
    virtual void reset_user(const std::string& user_id) = 0;

    virtual Json::Value user_totals_by_day(const std::string& user_id,
                                           const std::string& start_date,
                                           const std::string& end_date) = 0;
    virtual Json::Value user_totals_by_month(const std::string& user_id,
                                             int year) = 0;
    virtual Json::Value user_totals_by_year(const std::string& user_id) = 0;
    virtual Json::Value transfer_timeline(const std::string& transfer_id) = 0;
};

} // namespace tf::application