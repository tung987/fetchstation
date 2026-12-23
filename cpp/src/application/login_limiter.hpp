#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

namespace tf::application
{

// Slows down guessing passwords. After some failures an address must wait
// before it may try again, and each further failure doubles the wait.
//
// Failures count for an address together with a user name, so that nobody can
// lock out a user from elsewhere, and with a higher threshold for the address
// alone, so that trying many user names does not help.
class LoginLimiter
{
public:
    using Clock = std::chrono::steady_clock;

    static constexpr int kUserAttempts = 5;
    static constexpr int kAddressAttempts = 20;
    static constexpr std::chrono::seconds kFirstWait{5};
    static constexpr std::chrono::seconds kLongestWait{300};
    static constexpr std::chrono::minutes kForgetAfter{30};

    explicit LoginLimiter(std::function<Clock::time_point()> now = Clock::now) : now_(std::move(now)) {}

    // Call before checking a password. Returns how long to wait, or zero if the
    // attempt may go ahead. It then counts as failed until succeeded() is
    // called, so attempts made at the same time cannot slip through.
    std::chrono::seconds attempt(const std::string& address, const std::string& username)
    {
        std::lock_guard lock(mutex_);
        const auto now = now_();
        forget_old(now);
        const auto user = user_key(address, username);
        const auto until = std::max(blocked_until(address), blocked_until(user));
        if (until > now) return std::chrono::ceil<std::chrono::seconds>(until - now);
        add_failure(entries_[address], kAddressAttempts, now);
        add_failure(entries_[user], kUserAttempts, now);
        return std::chrono::seconds{0};
    }

    // The password was right: only takes back this attempt for the address, so
    // signing in to an own account does not allow more guesses at others.
    void succeeded(const std::string& address, const std::string& username)
    {
        std::lock_guard lock(mutex_);
        entries_.erase(user_key(address, username));
        const auto it = entries_.find(address);
        if (it == entries_.end()) return;
        it->second.blocked_until = {};
        if (--it->second.failures <= 0) entries_.erase(it);
    }

    std::size_t size() const
    {
        std::lock_guard lock(mutex_);
        return entries_.size();
    }

private:
    struct Entry
    {
        int failures{0};
        Clock::time_point last{};
        Clock::time_point blocked_until{};
    };

    // Long names are cut, so that they cannot fill the memory.
    static std::string user_key(const std::string& address, const std::string& username)
    {
        return address + '\n' + username.substr(0, 64);
    }

    Clock::time_point blocked_until(const std::string& key) const
    {
        const auto it = entries_.find(key);
        return it == entries_.end() ? Clock::time_point{} : it->second.blocked_until;
    }

    static void add_failure(Entry& entry, int allowed, Clock::time_point now)
    {
        ++entry.failures;
        entry.last = now;
        if (entry.failures < allowed) return;
        const int doublings = std::min(entry.failures - allowed, 10);
        entry.blocked_until = now + std::min(kFirstWait * (1 << doublings), kLongestWait);
    }

    void forget_old(Clock::time_point now)
    {
        if (now < next_cleanup_) return;
        next_cleanup_ = now + std::chrono::minutes(1);
        std::erase_if(entries_, [&](const auto& item) { return now - item.second.last >= kForgetAfter; });
    }

    mutable std::mutex mutex_;
    std::function<Clock::time_point()> now_;
    Clock::time_point next_cleanup_{};
    std::unordered_map<std::string, Entry> entries_;
};

} // namespace tf::application
