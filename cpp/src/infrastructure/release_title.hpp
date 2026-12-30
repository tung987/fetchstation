#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tf::infrastructure
{

// What the name of a film or series release says, such as
// "Paper.Plane.2026.1080p.BluRay.x264-GRP": "Paper Plane (2026)", and 1080p, Blu-ray, H.264.
struct ReleaseTitle
{
    std::string title;
    std::vector<std::string> tags;
    bool operator==(const ReleaseTitle&) const = default;
};

// Reads release names. It is a guess, so it gives nothing if anything is unclear;
// the full name is shown then.
class ReleaseTitleReader
{
public:
    static std::optional<ReleaseTitle> read(std::string_view name)
    {
        if (name.empty() || name.size() > 500) return std::nullopt;
        for (const bool drop_group : {true, false})
        {
            ReleaseTitle result;
            const auto text = without_brackets(without_extension(name), drop_group, result.tags);
            if (!parse(text, result)) continue;
            // "[Paper Plane] 2026": the brackets held the title, not who made it
            if (drop_group && std::none_of(result.title.begin(), result.title.end(), [](char c) { return alnum(c) ? !digit(c) : static_cast<unsigned char>(c) >= 0x80; })) continue;
            return result;
        }
        return std::nullopt;
    }

private:
    struct Token { std::string low; std::size_t begin, end; };
    struct Word { std::string_view text, label; bool strong; };  // Strong ones never belong to a title

    static constexpr std::array words{
        Word{"2160p", "4K", true}, Word{"1440p", "1440p", true}, Word{"1080p", "1080p", true}, Word{"1080i", "1080i", true},
        Word{"720p", "720p", true}, Word{"576p", "576p", true}, Word{"480p", "480p", true}, Word{"4k", "4K", false}, Word{"uhd", "4K", false},
        Word{"blu ray", "Blu-ray", true}, Word{"bluray", "Blu-ray", true}, Word{"bdrip", "BDRip", true}, Word{"brrip", "BRRip", true},
        Word{"remux", "Remux", true}, Word{"web dl", "WEB-DL", true}, Word{"webdl", "WEB-DL", true}, Word{"webrip", "WEBRip", true},
        Word{"web rip", "WEBRip", true}, Word{"web", "WEB", false}, Word{"hdtv", "HDTV", true}, Word{"hdrip", "HDRip", true},
        Word{"dvdrip", "DVDRip", true}, Word{"dvd", "DVD", false}, Word{"hdcam", "HDCAM", true},
        Word{"dolby vision", "Dolby Vision", false}, Word{"dovi", "Dolby Vision", false}, Word{"dv", "Dolby Vision", false},
        Word{"hdr10+", "HDR10+", false}, Word{"hdr10", "HDR10", false}, Word{"hdr", "HDR", false}, Word{"imax", "IMAX", false},
        Word{"x264", "H.264", true}, Word{"h264", "H.264", true}, Word{"h 264", "H.264", true}, Word{"avc", "H.264", true},
        Word{"x265", "H.265", true}, Word{"h265", "H.265", true}, Word{"h 265", "H.265", true}, Word{"hevc", "H.265", true},
        Word{"av1", "AV1", true}, Word{"xvid", "XviD", true}, Word{"10bit", "10-bit", true}, Word{"10 bit", "10-bit", true},
        Word{"atmos", "Dolby Atmos", false}, Word{"truehd", "Dolby TrueHD", true}, Word{"dts hd", "DTS-HD", true}, Word{"dts", "DTS", true},
        Word{"dts x", "DTS:X", true}, Word{"ddp5", "Dolby Digital+", true}, Word{"ddp2", "Dolby Digital+", true}, Word{"ddp", "Dolby Digital+", true},
        Word{"eac3", "Dolby Digital+", true}, Word{"dd5", "Dolby Digital", true}, Word{"ac3", "Dolby Digital", true},
        Word{"aac", "AAC", false}, Word{"aac2", "AAC", true}, Word{"aac5", "AAC", true}, Word{"flac", "FLAC", false},
        // Known, but not worth showing
        Word{"amzn", "", false}, Word{"nf", "", false}, Word{"dsnp", "", false}, Word{"hmax", "", false}, Word{"atvp", "", false},
        Word{"proper", "", false}, Word{"repack", "", false}, Word{"complete", "", false}};

    static bool alnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }
    static bool digit(char c) { return c >= '0' && c <= '9'; }
    static bool digits(std::string_view text) { return !text.empty() && std::all_of(text.begin(), text.end(), digit); }
    static std::string upper(std::string text)
    {
        for (auto& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return text;
    }

    static std::vector<Token> tokens(std::string_view text)
    {
        std::vector<Token> result;
        for (std::size_t i = 0; i < text.size();)
        {
            if (!alnum(text[i])) { ++i; continue; }
            Token token{{}, i, i};
            for (; i < text.size() && (alnum(text[i]) || text[i] == '+'); ++i)
                token.low += static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
            token.end = i;
            result.push_back(std::move(token));
        }
        return result;
    }

    // The known word at a token, and whether it takes the next token too
    static const Word* known(const std::vector<Token>& list, std::size_t at, bool& pair)
    {
        const auto find = [](const std::string& text) {
            const auto it = std::find_if(words.begin(), words.end(), [&](const Word& word) { return word.text == text; });
            return it == words.end() ? nullptr : &*it;
        };
        pair = false;
        if (at + 1 < list.size() && list[at + 1].begin == list[at].end + 1)
            if (const auto* word = find(list[at].low + " " + list[at + 1].low)) { pair = true; return word; }
        return find(list[at].low);
    }

    static std::string_view without_extension(std::string_view name)
    {
        const auto dot = name.rfind('.');
        if (dot == std::string_view::npos) return name;
        std::string low;
        for (const char c : name.substr(dot + 1)) low += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const auto* known : {"mkv", "mp4", "avi", "ts", "m2ts", "wmv", "mov", "webm", "iso", "rar", "zip", "7z", "torrent", "nzb"})
            if (low == known) return name.substr(0, dot);
        return name;
    }

    static bool contains(std::string_view text, std::initializer_list<const char*> parts)
    {
        return std::any_of(parts.begin(), parts.end(), [&](const char* part) { return text.find(part) != std::string_view::npos; });
    }

    static bool web_address(std::string_view text)
    {
        const auto list = tokens(text);
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            if (list[i].low == "www") return true;
            if (i == 0 || text[list[i].begin - 1] != '.' || list[i - 1].end + 1 != list[i].begin) continue;
            if (list[i].end < text.size() && text[list[i].end] == '.') continue;
            for (const auto* domain : {"com", "net", "org", "cc", "tv", "info", "xyz", "vip", "club"})
                if (list[i].low == domain) return true;
        }
        return false;
    }

    // Takes out what in brackets is not part of the title: addresses of sites, who made it,
    // and languages, which become tags. The other brackets are replaced by spaces.
    static std::string without_brackets(std::string_view text, bool drop_group, std::vector<std::string>& tags)
    {
        std::string result;
        const auto starts = [&](std::size_t at, std::string_view what) { return text.substr(at, what.size()) == what; };
        for (std::size_t i = 0; i < text.size();)
        {
            const bool wide = starts(i, "【");
            if (!wide && text[i] != '[') { result += text[i++]; continue; }
            const std::size_t open = wide ? 3 : 1;
            const auto end = text.find(wide ? "】" : "]", i + open);
            if (end == std::string_view::npos) { result += ' '; i += open; continue; }
            const auto inside = text.substr(i + open, end - i - open);
            const bool ascii = std::all_of(inside.begin(), inside.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
            if (web_address(inside) || contains(inside, {"字幕组", "字幕社", "压制组"})) result += ' ';
            else if (contains(inside, {"字幕", "音轨", "配音", "双语", "国语", "粤语", "中字"}))
            {
                tags.emplace_back(inside);
                result += ' ';
            }
            else if (drop_group && i == 0 && ascii) result += ' ';
            else result.append(" [").append(inside).append("] ");
            i = end + open;
        }
        return result;
    }

    // "s01", "s01e02", "s01e02e03" or "1x02"
    static bool episode(const std::string& low)
    {
        const auto x = low.find('x');
        if (x != std::string::npos && x > 0 && x < 3 && low.size() - x == 3 && digits(low.substr(0, x)) && digits(low.substr(x + 1))) return true;
        if (low.size() < 3 || low[0] != 's' || !digit(low[1])) return false;
        std::size_t i = 1;
        while (i < low.size() && digit(low[i])) ++i;
        if (i > 3) return false;
        if (i == low.size()) return i == 3;
        while (i < low.size())
        {
            const auto start = ++i;
            if (low[start - 1] != 'e') return false;
            while (i < low.size() && digit(low[i])) ++i;
            if (i == start || i - start > 4) return false;
        }
        return true;
    }
    static bool more_episodes(const std::string& low) { return episode(low) || (low.size() >= 2 && low[0] == 'e' && digits(low.substr(1))); }

    static bool between(const std::string& text, int low, int high)
    {
        if (!digits(text) || text.size() > 4) return false;
        const int value = std::stoi(text);
        return value >= low && value <= high;
    }

    // Dots and underscores to spaces, except in "Dr. No", "9.11" and "S.W.A.T"
    static std::string clean(std::string_view text)
    {
        std::string spaced;
        const auto letter_alone = [&](std::size_t at) {
            return at < text.size() && std::isalpha(static_cast<unsigned char>(text[at])) &&
                (at == 0 || !(alnum(text[at - 1]) || static_cast<unsigned char>(text[at - 1]) >= 0x80)) &&
                (at + 1 >= text.size() || !(alnum(text[at + 1]) || static_cast<unsigned char>(text[at + 1]) >= 0x80));
        };
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            char c = text[i];
            if (c == '_' || c == '[' || c == ']') c = ' ';
            else if (c == '.' && i > 0 && i + 1 < text.size() && text[i + 1] != ' ' &&
                     !(digit(text[i - 1]) && digit(text[i + 1])) && !(letter_alone(i - 1) && letter_alone(i + 1))) c = ' ';
            if (c == ' ' && (spaced.empty() || spaced.back() == ' ')) continue;
            spaced += c;
        }
        const auto first = spaced.find_first_not_of(" .-)}+,"), last = spaced.find_last_not_of(" .-({+,");
        return first == std::string::npos || last == std::string::npos || last < first ? "" : spaced.substr(first, last - first + 1);
    }

    // The words of a part that no tag stands for, such as the title of an episode
    static std::string others(std::string_view text)
    {
        const auto list = tokens(text);
        std::string rest;
        std::size_t from = 0;
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            bool pair = false;
            if (!known(list, i, pair)) continue;
            rest.append(text.substr(from, list[i].begin - from));
            if (pair) ++i;
            from = list[i].end;
        }
        return clean(rest.append(text.substr(from)));
    }

    static bool parse(const std::string& text, ReleaseTitle& result)
    {
        constexpr auto none = std::string::npos;
        const auto list = tokens(text);
        std::size_t strong = none, season = none, year = none;
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            if (season == none && strong == none && episode(list[i].low)) season = i;
            bool pair = false;
            const auto* word = known(list, i, pair);
            if (word && word->strong && strong == none) strong = i;
        }
        const auto before = std::min({strong, season, list.size()});
        for (std::size_t i = 0; i < before; ++i)
            if (list[i].low.size() == 4 && between(list[i].low, 1920, 2035) && !clean(std::string_view(text).substr(0, list[i].begin)).empty()) year = i;
        if (strong == none && year != none)
            for (std::size_t i = year + 1; i < list.size() && strong == none; ++i)
            {
                bool pair = false;
                if (const auto* word = known(list, i, pair); word && !word->label.empty()) strong = i;
            }
        if (strong == none && season == none) return false;

        const std::string_view view(text);
        const auto end = strong == none ? text.size() : list[strong].begin;
        // An episode that is only named after the quality would be lost
        if (strong != none)
        {
            for (std::size_t i = strong + 1; i < list.size(); ++i)
                if (more_episodes(list[i].low) || (digits(list[i].low) && list[i].low.size() < 4 && text[list[i].begin - 1] == '[') ||
                    ((list[i].low.starts_with("part") || list[i].low.starts_with("disc") || list[i].low.starts_with("cd")) && digit(list[i].low.back()))) return false;
            if (contains(view.substr(end), {"第", "集", "话", "話"})) return false;
        }

        // The title, the year or date, and the episode, with any words between them
        std::size_t at = 0;
        std::string title;
        const auto add = [&](const std::string& part) { if (!part.empty()) title += (title.empty() ? "" : " ") + part; };
        if (year != none)
        {
            add(clean(view.substr(0, list[year].begin)));
            at = list[year].end;
            if (view.substr(at).starts_with("年")) at += std::string_view("年").size();
            if (year + 2 < list.size() && year + 2 < std::min(strong, season) && list[year + 1].low.size() == 2 && between(list[year + 1].low, 1, 12) &&
                list[year + 2].low.size() == 2 && between(list[year + 2].low, 1, 31))
            {
                add(list[year].low + "-" + list[year + 1].low + "-" + list[year + 2].low);
                at = list[year + 2].end;
            }
            else add("(" + list[year].low + ")");
        }
        if (season != none)
        {
            const auto part = view.substr(at, list[season].begin - at);
            add(at ? others(part) : clean(part));
            if (title.empty()) return false;
            auto name = digit(list[season].low[0]) ? list[season].low : upper(list[season].low);
            at = list[season].end;
            for (std::size_t i = season + 1; i < list.size() && list[i].begin == at + 1; ++i)
            {
                const bool range = text[at] == '-' && digits(list[i].low) && list[i].low.size() <= 3;
                if (!range && !more_episodes(list[i].low)) break;
                name += (text[at] == '-' ? "-" : "") + upper(list[i].low);
                at = list[i].end;
            }
            add(name);
        }
        if (at < end)
        {
            const auto part = view.substr(at, end - at);
            add(at ? others(part) : clean(part));
        }
        if (title.empty()) return false;
        result.title = std::move(title);

        std::vector<std::string> tags;
        const auto tag = [&](std::string_view label) {
            if (!label.empty() && std::find(tags.begin(), tags.end(), label) == tags.end()) tags.emplace_back(label);
        };
        const auto first = year != none ? year + 1 : season != none ? season + 1 : strong;
        for (std::size_t i = first; i < list.size(); ++i)
        {
            bool pair = false;
            if (const auto* word = known(list, i, pair)) tag(word->label);
            if (pair) ++i;
        }
        for (const auto& language : result.tags) tag(language);
        result.tags = std::move(tags);
        return true;
    }
};

} // namespace tf::infrastructure
