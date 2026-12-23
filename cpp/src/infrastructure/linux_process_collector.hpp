#pragma once

#include <json/json.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <unistd.h>

namespace tf::infrastructure
{

class LinuxProcessCollector
{
public:
    explicit LinuxProcessCollector(std::filesystem::path proc_root = "/proc")
        : proc_root_(std::move(proc_root)) {}

    static bool valid_pid(std::string_view text)
    {
        return !text.empty() &&
            std::all_of(text.begin(), text.end(), [](unsigned char c) {
                return c >= '0' && c <= '9';
            }) && text != "0";
    }

    Json::Value list(const std::vector<std::string>& allowed_names) const
    {
        Json::Value processes(Json::arrayValue);
        const std::unordered_set<std::string> allowed(allowed_names.begin(), allowed_names.end());
        if (allowed.empty()) return processes;

        std::ifstream uptime_file(proc_root_ / "uptime");
        double system_uptime = 0;
        uptime_file >> system_uptime;

        std::ifstream memory_file(proc_root_ / "meminfo");
        unsigned long long total_memory_kb = 0;
        std::string key, unit;
        while (memory_file >> key)
        {
            if (key == "MemTotal:")
            {
                memory_file >> total_memory_kb >> unit;
                break;
            }
            std::string rest;
            std::getline(memory_file, rest);
        }

        const long ticks = sysconf(_SC_CLK_TCK);
        const long page_size = sysconf(_SC_PAGESIZE);
        const auto cores = std::max(1u, std::thread::hardware_concurrency());
        std::error_code ec;
        std::filesystem::directory_iterator entries(proc_root_, ec);
        if (ec) return processes;

        for (const auto& entry : entries)
        {
            const std::string pid_text = entry.path().filename().string();
            if (!valid_pid(pid_text)) continue;

            std::ifstream stat_file(entry.path() / "stat");
            std::string stat;
            if (!std::getline(stat_file, stat)) continue;
            const auto open = stat.find('(');
            const auto close = stat.rfind(')');
            if (open == std::string::npos || close == std::string::npos || close <= open)
                continue;

            const std::string comm = stat.substr(open + 1, close - open - 1);
            std::ifstream cmdline_file(entry.path() / "cmdline", std::ios::binary);
            std::string command;
            std::getline(cmdline_file, command, '\0');
            std::string name = std::filesystem::path(command).filename().string();
            if (name.empty()) name = comm;
            if (!allowed.contains(name)) continue;

            std::istringstream fields(stat.substr(close + 2));
            std::vector<std::string> values;
            std::string value;
            while (fields >> value) values.push_back(value);
            // Indices are relative to field 3 (state).
            if (values.size() <= 21 || ticks <= 0 || page_size <= 0) continue;
            try
            {
                const auto user_ticks = std::stoull(values[11]);
                const auto system_ticks = std::stoull(values[12]);
                const auto start_ticks = std::stoull(values[19]);
                const auto rss_pages = std::stoll(values[21]);
                const double elapsed = std::max(0.0, system_uptime -
                    static_cast<double>(start_ticks) / ticks);
                const double cpu = elapsed > 0
                    ? 100.0 * (user_ticks + system_ticks) / ticks / elapsed / cores : 0.0;
                const double memory = total_memory_kb > 0
                    ? 100.0 * std::max(0LL, rss_pages) * page_size /
                        (1024.0 * total_memory_kb) : 0.0;

                Json::Value process;
                process["pid"] = std::stoul(pid_text);
                process["name"] = name;
                process["cpu_percent"] = cpu;
                process["memory_percent"] = memory;
                process["elapsed_seconds"] = elapsed;
                processes.append(process);
            }
            catch (const std::exception&) { continue; }
        }
        return processes;
    }

    bool allowed_process(const std::string& pid,
                         const std::vector<std::string>& names) const
    {
        if (!valid_pid(pid)) return false;
        const auto processes = list(names);
        for (const auto& process : processes)
            if (std::to_string(process["pid"].asUInt()) == pid) return true;
        return false;
    }

private:
    std::filesystem::path proc_root_;
};

} // namespace tf::infrastructure