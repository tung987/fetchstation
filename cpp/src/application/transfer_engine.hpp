#pragma once

#include "../domain/transfer.hpp"

#include <optional>
#include <string>

namespace tf::application
{

// Lifecycle shared by every protocol engine. The TransferScheduler serialises
// all calls, so engines only synchronise with threads they create themselves.
class TransferEngine
{
public:
    virtual ~TransferEngine() = default;

    // Start a transfer, continuing from partial data left by an earlier run.
    // Failures are reported by status() after poll(), never thrown.
    virtual void start(const tf::domain::Transfer& transfer) = 0;
    virtual void pause(const std::string& transfer_id) = 0;
    virtual void resume(const std::string& transfer_id) = 0;
    // Stop and discard partial data.
    virtual void cancel(const std::string& transfer_id) = 0;

    virtual std::optional<tf::domain::TransferStatus> status(const std::string& transfer_id) = 0;
    virtual std::optional<tf::domain::TransferStats> stats(const std::string&) { return std::nullopt; }

    // Why the transfer failed; empty if it has not.
    virtual std::string error(const std::string&) { return {}; }

    // The file this engine wrote for the transfer, once it is known.
    virtual std::optional<std::string> output_path(const std::string&) { return std::nullopt; }

    // Limits for one transfer. May be called before start() and while running.
    virtual void set_limits(const std::string&, const tf::domain::TransferLimits&) {}

    // Drop all state for a transfer, including partial files of a stopped one.
    virtual void forget(const tf::domain::Transfer&) {}

    // Collect progress and completion. Called from the scheduler's poll loop.
    virtual void poll() {}
};

} // namespace tf::application
