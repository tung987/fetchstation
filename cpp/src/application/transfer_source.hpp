#pragma once

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace tf::application
{

enum class SourceType { BitTorrent, YouTube, Ed2k, Usenet, Fetch };

// Marks a web link that leads to a torrent although its address does not show
// it, such as "download.php?id=5". Fragments are never sent to the server.
inline constexpr std::string_view kTorrentMarker = "#.torrent";
// The same for NZB files, which list the parts of a Usenet download.
inline constexpr std::string_view kNzbMarker = "#.nzb";

// Whether a web link in lower case leads to an NZB file. Usenet indexers write
// "/getnzb/ID.nzb&i=1&r=KEY" or "/api?t=get&id=ID&apikey=KEY".
inline bool is_nzb_link(std::string_view text)
{
    if (!text.starts_with("http://") && !text.starts_with("https://")) return false;
    if (text.ends_with(kNzbMarker)) return true;
    const auto path = text.substr(0, text.find_first_of("?&#"));
    if (path.ends_with(".nzb")) return true;
    return path.ends_with("/api") && (text.find("?t=get&") != std::string_view::npos || text.find("&t=get&") != std::string_view::npos ||
                                      text.ends_with("&t=get"));
}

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
    if (scheme == std::string::npos ? text.ends_with(".nzb") : is_nzb_link(text)) return SourceType::Usenet;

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

inline std::string as_nzb_source(const std::string& link)
{
    return classify_source(link) == SourceType::Usenet ? link : link.substr(0, link.find('#')) + std::string(kNzbMarker);
}

// Stored NZB files are named "nzb-<16 random characters>-<original name>.nzb",
// because the original name is what tells people about the download.
inline std::string nzb_title(const std::string& path)
{
    auto name = path.substr(path.rfind('/') + 1);
    if (name.starts_with("nzb-") && name.size() > 21 && name[20] == '-') name.erase(0, 21);
    if (name.size() > 4 && name.ends_with(".nzb")) name.resize(name.size() - 4);
    return name;
}

} // namespace tf::application
