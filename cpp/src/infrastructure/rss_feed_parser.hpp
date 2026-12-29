#pragma once

#include "../application/transfer_source.hpp"
#include "../domain/rss_feed_item.hpp"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace tf::infrastructure
{

// Extracts entries from RSS 2.0 and Atom feeds. Deliberately tolerant, since
// many torrent feeds are not well-formed XML.
class RssFeedParser
{
public:
    static std::vector<tf::domain::RssFeedItem> parse(const std::string& xml, const std::string& feed_url)
    {
        std::vector<tf::domain::RssFeedItem> items;
        for (const std::string_view name : {"item", "entry"})
        {
            Element element;
            for (std::size_t position = 0; find(xml, name, position, element); position = element.end)
            {
                tf::domain::RssFeedItem item;
                item.feed_url = feed_url;
                item.title = text(element.content, "title");
                item.description = text(element.content, "description");
                if (item.description.empty()) item.description = text(element.content, "summary");
                item.link = text(element.content, "link");
                for (const auto* date : {"pubDate", "published", "updated"})
                    if (item.published_at <= 0) item.published_at = parse_date(text(element.content, date));

                Element part;
                if (find(element.content, "enclosure", 0, part)) use_enclosure(item, part.tag, "url");
                for (std::size_t at = 0; find(element.content, "link", at, part); at = part.end)
                {
                    const auto relation = attribute(part.tag, "rel");
                    if (relation == "enclosure" && item.enclosure_url.empty()) use_enclosure(item, part.tag, "href");
                    else if (item.link.empty() && (relation.empty() || relation == "alternate"))
                        item.link = attribute(part.tag, "href");
                }
                if (item.link.empty()) item.link = item.enclosure_url;
                if (item.link.empty()) continue;
                item.id = std::to_string(std::hash<std::string>{}(feed_url + "\n" + item.link));
                items.push_back(std::move(item));
            }
        }
        return items;
    }

    // Resolve CDATA sections and character references.
    static std::string decode(std::string_view text)
    {
        std::string result;
        while (!text.empty())
        {
            if (text.starts_with("<![CDATA["))
            {
                const auto end = std::min(text.find("]]>"), text.size());
                result += text.substr(9, end - 9);
                text.remove_prefix(std::min(end + 3, text.size()));
                continue;
            }
            const auto end = text.front() == '&' ? text.substr(0, 12).find(';') : std::string_view::npos;
            const auto decoded = end == std::string_view::npos ? std::string{} : reference(text.substr(1, end - 1));
            if (decoded.empty()) { result += text.front(); text.remove_prefix(1); }
            else { result += decoded; text.remove_prefix(end + 1); }
        }
        const auto first = result.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return "";
        return result.substr(first, result.find_last_not_of(" \t\r\n") - first + 1);
    }

    // The value of an attribute in a tag such as <enclosure url="...">
    static std::string attribute(std::string_view tag, std::string_view name)
    {
        for (std::size_t position = 0; (position = tag.find('=', position)) != std::string_view::npos; ++position)
        {
            auto end = position;
            while (end > 0 && std::isspace(static_cast<unsigned char>(tag[end - 1]))) --end;
            if (end <= name.size() || !matches(tag, end - name.size(), name) ||
                !std::isspace(static_cast<unsigned char>(tag[end - name.size() - 1]))) continue;
            const auto quote = tag.find_first_not_of(" \t\r\n", position + 1);
            if (quote == std::string_view::npos || (tag[quote] != '"' && tag[quote] != '\'')) continue;
            const auto close = tag.find(tag[quote], quote + 1);
            if (close != std::string_view::npos) return decode(tag.substr(quote + 1, close - quote - 1));
        }
        return "";
    }

private:
    static bool matches(std::string_view xml, std::size_t position, std::string_view name)
    {
        if (xml.size() < position + name.size()) return false;
        return std::equal(name.begin(), name.end(), xml.begin() + static_cast<std::ptrdiff_t>(position), [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        });
    }

    struct Element
    {
        std::string_view tag, content;
        std::size_t end{0};
    };

    static bool find(std::string_view xml, std::string_view name, std::size_t position, Element& result)
    {
        while ((position = xml.find('<', position)) != std::string_view::npos)
        {
            if (xml.substr(position).starts_with("<![CDATA["))
            {
                position = xml.find("]]>", position);
                continue;
            }
            const auto after = position + 1 + name.size();
            if (!matches(xml, position + 1, name) || after >= xml.size() ||
                std::string_view(" \t\r\n/>").find(xml[after]) == std::string_view::npos) { ++position; continue; }
            const auto close = xml.find('>', after);
            if (close == std::string_view::npos) return false;
            result.tag = xml.substr(position, close - position);
            result.content = {};
            result.end = close + 1;
            if (xml[close - 1] == '/') return true;
            for (auto end = xml.find("</", close); end != std::string_view::npos; end = xml.find("</", end + 2))
                if (matches(xml, end + 2, name) && end + 2 + name.size() < xml.size() &&
                    (xml[end + 2 + name.size()] == '>' || std::isspace(static_cast<unsigned char>(xml[end + 2 + name.size()]))))
                {
                    result.content = xml.substr(close + 1, end - close - 1);
                    result.end = end + 2 + name.size();
                    break;
                }
            return true;
        }
        return false;
    }

    static std::string text(std::string_view xml, std::string_view name)
    {
        Element element;
        return find(xml, name, 0, element) ? decode(element.content) : "";
    }

    static void use_enclosure(tf::domain::RssFeedItem& item, std::string_view tag, std::string_view link)
    {
        item.enclosure_url = attribute(tag, link);
        const auto size = attribute(tag, "length");
        if (!size.empty() && size.size() < 18 && size.find_first_not_of("0123456789") == std::string::npos)
            item.enclosure_size = std::stoll(size);
        if (attribute(tag, "type").find("bittorrent") != std::string::npos)
            item.enclosure_url = tf::application::as_torrent_source(item.enclosure_url);
        else if (attribute(tag, "type").find("nzb") != std::string::npos)
            item.enclosure_url = tf::application::as_nzb_source(item.enclosure_url);
    }

    static std::int64_t parse_date(const std::string& date)
    {
        if (date.empty()) return 0;
        // curl reads RFC 822 dates; ISO 8601 needs its separators changed.
        std::string value = date;
        if (value.size() >= 19 && value[4] == '-' && value[10] == 'T')
        {
            value = value.substr(0, 4) + value.substr(5, 2) + value.substr(8, 2) + " " + value.substr(11, 8);
            if (const auto zone = date.find_first_of("+-", 19); zone != std::string::npos && date.size() >= zone + 6)
                value += " " + date.substr(zone, 3) + date.substr(zone + 4, 2);
        }
        return std::max<std::int64_t>(0, curl_getdate(value.c_str(), nullptr));
    }

    static std::string reference(std::string_view name)
    {
        if (name == "amp") return "&";
        if (name == "lt") return "<";
        if (name == "gt") return ">";
        if (name == "quot") return "\"";
        if (name == "apos") return "'";
        if (name == "nbsp") return " ";
        if (name.size() < 2 || name[0] != '#') return "";
        const bool hex = name[1] == 'x' || name[1] == 'X';
        const std::string digits(name.substr(hex ? 2 : 1));
        if (digits.empty() || digits.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789") != std::string::npos) return "";
        const auto code = std::stoul(digits, nullptr, hex ? 16 : 10);
        if (code == 0 || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)) return "";
        std::string out;
        if (code < 0x80) out += static_cast<char>(code);
        else if (code < 0x800) { out += static_cast<char>(0xC0 | code >> 6); out += static_cast<char>(0x80 | (code & 63)); }
        else if (code < 0x10000)
        {
            out += static_cast<char>(0xE0 | code >> 12);
            out += static_cast<char>(0x80 | (code >> 6 & 63));
            out += static_cast<char>(0x80 | (code & 63));
        }
        else
        {
            out += static_cast<char>(0xF0 | code >> 18);
            out += static_cast<char>(0x80 | (code >> 12 & 63));
            out += static_cast<char>(0x80 | (code >> 6 & 63));
            out += static_cast<char>(0x80 | (code & 63));
        }
        return out;
    }
};

} // namespace tf::infrastructure
