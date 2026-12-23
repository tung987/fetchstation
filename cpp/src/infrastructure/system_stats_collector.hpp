#pragma once

#include <json/json.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace tf::infrastructure
{

class SystemStatsCollector
{
public:
    explicit SystemStatsCollector(std::string proc_root = "/proc")
        : proc_root_(std::move(proc_root)) {}

    static Json::Value parse_cpu(const std::string& text)
    {
        std::istringstream stream(text);
        std::string label;
        uint64_t user = 0, nice = 0, system = 0, idle = 0;
        uint64_t iowait = 0, irq = 0, softirq = 0, steal = 0;
        stream >> label >> user >> nice >> system >> idle
               >> iowait >> irq >> softirq >> steal;
        Json::Value result;
        const uint64_t idle_total = idle + iowait;
        const uint64_t total = user + nice + system + idle_total + irq + softirq + steal;
        result["total"] = Json::UInt64(total);
        result["idle"] = Json::UInt64(idle_total);
        return result;
    }

    static Json::Value parse_memory(const std::string& text)
    {
        std::istringstream stream(text);
        std::string key, unit;
        uint64_t value = 0, total = 0, available = 0;
        while (stream >> key >> value >> unit)
        {
            if (key == "MemTotal:") total = value;
            if (key == "MemAvailable:") available = value;
        }
        Json::Value result;
        result["total_bytes"] = Json::UInt64(total * 1024);
        result["available_bytes"] = Json::UInt64(available * 1024);
        result["percent"] = total
            ? 100.0 * static_cast<double>(total - std::min(total, available)) / total
            : 0.0;
        return result;
    }

    Json::Value collect(const std::vector<std::string>& mounts)
    {
        Json::Value result;
        std::ifstream cpu_file(proc_root_ + "/stat");
        std::string cpu_line;
        std::getline(cpu_file, cpu_line);
        const auto cpu = parse_cpu(cpu_line);
        const uint64_t total = cpu["total"].asUInt64();
        const uint64_t idle = cpu["idle"].asUInt64();
        double percent = 0.0;
        if (previous_total_ && total > previous_total_)
        {
            const auto delta = total - previous_total_;
            const auto idle_delta = idle >= previous_idle_ ? idle - previous_idle_ : 0;
            percent = 100.0 * (delta - std::min(delta, idle_delta)) / delta;
        }
        previous_total_ = total;
        previous_idle_ = idle;
        result["cpu_percent"] = percent;

        std::ifstream memory_file(proc_root_ + "/meminfo");
        std::ostringstream memory_text;
        memory_text << memory_file.rdbuf();
        const auto memory = parse_memory(memory_text.str());
        result["memory_percent"] = memory["percent"];
        result["memory_total_bytes"] = memory["total_bytes"];
        result["memory_available_bytes"] = memory["available_bytes"];

        result["disk_usage"] = Json::arrayValue;
        for (const auto& mount : mounts)
        {
            struct statvfs stats {};
            if (statvfs(mount.c_str(), &stats) != 0) continue;
            const uint64_t total_bytes = static_cast<uint64_t>(stats.f_blocks) * stats.f_frsize;
            const uint64_t available_bytes = static_cast<uint64_t>(stats.f_bavail) * stats.f_frsize;
            Json::Value disk;
            disk["mount"] = mount;
            disk["total_bytes"] = Json::UInt64(total_bytes);
            disk["available_bytes"] = Json::UInt64(available_bytes);
            disk["percent"] = total_bytes
                ? 100.0 * (total_bytes - std::min(total_bytes, available_bytes)) / total_bytes
                : 0.0;
            result["disk_usage"].append(disk);
        }
        return result;
    }

private:
    std::string proc_root_;
    uint64_t previous_total_{0};
    uint64_t previous_idle_{0};
};

} // namespace tf::infrastructure