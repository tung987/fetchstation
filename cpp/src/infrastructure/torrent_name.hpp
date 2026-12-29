#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace tf::infrastructure
{

// Reads only as much of the bencoded text as is needed to find a name.
class TorrentNameReader
{
public:
    explicit TorrentNameReader(std::string_view text) : text_(text) {}

    // The name in the "info" part, preferably the one marked as UTF-8
    std::string read()
    {
        std::string name;
        if (!enter("info")) return name;
        while (at_ < text_.size() && text_[at_] != 'e')
        {
            const auto key = string();
            if (!key) break;
            if (*key == "name" || *key == "name.utf-8")
            {
                const auto value = string();
                if (!value) break;
                if (!value->empty()) name = *value;
                if (*key == "name.utf-8" && !name.empty()) break;
            }
            else if (*key == "pieces" && !name.empty()) break;  // Sorted, so all names were before it
            else if (!skip(0)) break;
        }
        return readable(name);
    }

private:
    bool enter(std::string_view wanted)
    {
        if (text_.empty() || text_[at_] != 'd') return false;
        ++at_;
        while (at_ < text_.size() && text_[at_] != 'e')
        {
            const auto key = string();
            if (!key) return false;
            if (*key == wanted) return at_ < text_.size() && text_[at_++] == 'd';
            if (!skip(0)) return false;
        }
        return false;
    }

    std::optional<std::string_view> string()
    {
        std::size_t length = 0, digits = 0;
        while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9' && ++digits < 10) length = length * 10 + static_cast<std::size_t>(text_[at_++] - '0');
        if (digits == 0 || at_ >= text_.size() || text_[at_] != ':' || length > text_.size() - at_ - 1) return std::nullopt;
        const auto value = text_.substr(at_ + 1, length);
        at_ += 1 + length;
        return value;
    }

    bool skip(int depth)
    {
        if (at_ >= text_.size() || depth > 50) return false;
        if (text_[at_] == 'i')
        {
            at_ = text_.find('e', at_);
            return at_ != std::string_view::npos && ++at_;
        }
        if (text_[at_] != 'l' && text_[at_] != 'd') return string().has_value();
        for (++at_; at_ < text_.size() && text_[at_] != 'e';) if (!skip(depth + 1)) return false;
        return at_++ < text_.size();
    }

    // Replaces control characters and what is not UTF-8, as libtorrent does for file names.
    static std::string readable(std::string_view name)
    {
        std::string result;
        for (std::size_t i = 0; i < name.size();)
        {
            const auto first = static_cast<unsigned char>(name[i]);
            const std::size_t length = first < 0x80 ? 1 : first >= 0xC2 && first < 0xE0 ? 2 : (first & 0xF0) == 0xE0 ? 3 : first >= 0xF0 && first < 0xF5 ? 4 : 0;
            bool valid = length > 0 && i + length <= name.size() && first >= 32 && first != 127;
            for (std::size_t k = 1; valid && k < length; ++k) valid = (static_cast<unsigned char>(name[i + k]) & 0xC0) == 0x80;
            if (valid) result.append(name.substr(i, length));
            else result += '_';
            i += valid ? length : 1;
        }
        return result;
    }

    std::string_view text_;
    std::size_t at_{0};
};

// The name of what a .torrent file downloads, or nothing if it cannot be read.
// Pages ask again and again, so names are kept.
inline std::string torrent_name(const std::string& path)
{
    static std::mutex mutex;
    static std::map<std::string, std::string> known;
    std::lock_guard lock(mutex);
    if (const auto it = known.find(path); it != known.end()) return it->second;
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error) || std::filesystem::file_size(path, error) > 64 * 1024 * 1024 || error) return {};
    std::ifstream file(path, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    auto name = TorrentNameReader(text).read();
    if (known.size() >= 10000) known.clear();
    if (!name.empty()) known[path] = name;
    return name;
}

} // namespace tf::infrastructure
