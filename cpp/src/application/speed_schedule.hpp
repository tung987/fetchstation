#pragma once

#include <array>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>

namespace tf::application
{

// Limits for all transfers together during some hours of the week.
struct SpeedSchedule
{
    static constexpr std::array<const char*, 7> kDays{"mon", "tue", "wed", "thu", "fri", "sat", "sun"};

    bool enabled{false};
    int from{0}, to{0};                // Minutes since midnight; the same time means all day
    std::array<bool, 7> days{};        // From Monday
    std::int64_t max_download_rate{0};  // Bytes per second; zero is unlimited
    std::int64_t max_upload_rate{0};

    // Minutes since midnight of a time such as "08:30".
    static std::optional<int> parse_time(const std::string& text)
    {
        const auto digit = [&](std::size_t i) { return text[i] >= '0' && text[i] <= '9'; };
        if (text.size() != 5 || text[2] != ':' || !digit(0) || !digit(1) || !digit(3) || !digit(4)) return std::nullopt;
        const int hours = (text[0] - '0') * 10 + text[1] - '0', minutes = (text[3] - '0') * 10 + text[4] - '0';
        if (hours > 23 || minutes > 59) return std::nullopt;
        return hours * 60 + minutes;
    }

    // Hours past midnight belong to the day on which they began.
    bool active(const std::tm& now) const
    {
        if (!enabled) return false;
        const int minute = now.tm_hour * 60 + now.tm_min;
        const int today = (now.tm_wday + 6) % 7, yesterday = (today + 6) % 7;
        if (from == to) return days[today];
        if (from < to) return days[today] && minute >= from && minute < to;
        return (days[today] && minute >= from) || (days[yesterday] && minute < to);
    }
};

} // namespace tf::application
