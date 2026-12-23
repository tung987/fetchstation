#pragma once

#include <chrono>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace tf::application
{

class TransferLogger
{
public:
    explicit TransferLogger(std::filesystem::path directory)
        : directory_(std::move(directory))
    {
        std::error_code ec;
        std::filesystem::create_directories(directory_, ec);
        if (ec) directory_available_ = false;
    }

    void append(const std::string& id, const std::string& message)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto path = log_path(id);
        if (path.empty() || !directory_available_) return;
        std::ofstream output(path, std::ios::app);
        if (!output) return;
        const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
        const auto timestamp = *std::gmtime(&now);
        output << std::put_time(&timestamp, "%Y-%m-%dT%H:%M:%SZ") << " " << message << std::endl;
    }

    std::vector<std::string> last_lines(const std::string& id, std::size_t limit = 200) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto path = log_path(id);
        if (path.empty() || limit == 0) return {};
        std::ifstream input(path);
        std::deque<std::string> tail;
        std::string line;
        while (std::getline(input, line))
        {
            tail.push_back(line);
            if (tail.size() > limit) tail.pop_front();
        }
        return {tail.begin(), tail.end()};
    }

    std::filesystem::path log_path(const std::string& id) const
    {
        if (id.empty() || id == "." || id == ".." ||
            id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
            return {};
        return directory_ / (id + ".log");
    }

private:
    std::filesystem::path directory_;
    mutable std::mutex mutex_;
    bool directory_available_{true};
};

} // namespace tf::application
