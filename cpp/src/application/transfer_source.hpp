#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace tf::application
{

enum class SourceType { BitTorrent, YouTube, Ed2k, Fetch };

// Marks a web link that leads to a torrent although its address does not show
// it, such as "download.php?id=5". Fragments are never sent to the server.
inline constexpr std::string_view kTorrentMarker = "#.torrent";

inline SourceType classify_source(const std::string& source)
{
    std::string text = source;
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (text.starts_with("magnet:")) return SourceType::BitTorrent;
    if (text.starts_with("ed2k://")) return SourceType::Ed2k;

    const auto scheme = text.find("://");
    const auto path_end = scheme == std::string::npos ? std::string::npos : text.find_first_of("?#");
    if (std::string_view(text).substr(0, path_end).ends_with(".torrent") || text.ends_with(kTorrentMarker))
        return SourceType::BitTorrent;

    if (scheme != std::string::npos)
    {
        auto host = text.substr(scheme + 3, text.find_first_of("/?#", scheme + 3) - scheme - 3);
        if (const auto user = host.rfind('@'); user != std::string::npos) host.erase(0, user + 1);
        host = host.substr(0, host.find(':'));
        for (const std::string_view site : {"youtube.com", "youtu.be", "youtube-nocookie.com"})
            if (host == site || (host.ends_with(site) && host[host.size() - site.size() - 1] == '.'))
                return SourceType::YouTube;
    }
    return SourceType::Fetch;
}

// Whether a source names something remote. Anything else is a path on the
// server, which users may only refer to in limited cases.
inline bool is_remote_source(const std::string& source)
{
    std::string text = source.substr(0, 16);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const std::string_view scheme : {"http://", "https://", "ftp://", "ftps://", "sftp://", "scp://", "ed2k://", "magnet:?"})
        if (text.starts_with(scheme)) return true;
    return false;
}

// The form of a link known to lead to a torrent that classifies as one.
inline std::string as_torrent_source(const std::string& link)
{
    const bool web = is_remote_source(link) && link.substr(0, 4).find_first_not_of("htpHTP") == std::string::npos;
    return !web || classify_source(link) == SourceType::BitTorrent ? link
         : link.substr(0, link.find('#')) + std::string(kTorrentMarker);
}

} // namespace tf::application
