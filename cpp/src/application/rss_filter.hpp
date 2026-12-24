#pragma once

#include <algorithm>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace tf::application
{

// Chooses which feed items are downloaded by themselves.
//
// Each rule is a line of words that must all be part of the title, in any order
// and in upper or lower case. "-word" must not be part of it, and "feed:word"
// must be part of the feed's address. An item is wanted if a rule of `include`
// matches, or there are none, and no rule of `exclude` does.
class RssFilter
{
public:
    RssFilter() = default;
    RssFilter(std::vector<std::string> include, std::vector<std::string> exclude)
        : include_(parse(include)), exclude_(parse(exclude)) {}

    bool wants(const std::string& title, const std::string& feed_url) const
    {
        const auto text = lower(title), feed = lower(feed_url);
        const auto matches = [&](const Rule& rule) {
            return std::all_of(rule.begin(), rule.end(), [&](const std::string& word) {
                if (word.starts_with(kFeed)) return feed.find(word.substr(kFeed.size())) != std::string::npos;
                if (word.size() > 1 && word[0] == '-') return text.find(word.substr(1)) == std::string::npos;
                return text.find(word) != std::string::npos;
            });
        };
        return (include_.empty() || std::any_of(include_.begin(), include_.end(), matches)) &&
               std::none_of(exclude_.begin(), exclude_.end(), matches);
    }

private:
    using Rule = std::vector<std::string>;
    static constexpr std::string_view kFeed = "feed:";

    static std::string lower(std::string text)
    {
        for (auto& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return text;
    }

    static std::vector<Rule> parse(const std::vector<std::string>& lines)
    {
        std::vector<Rule> rules;
        for (const auto& line : lines)
        {
            std::istringstream words(lower(line));
            Rule rule;
            for (std::string word; words >> word;) rule.push_back(word);
            if (!rule.empty()) rules.push_back(std::move(rule));  // An empty line would match everything
        }
        return rules;
    }

    std::vector<Rule> include_, exclude_;
};

} // namespace tf::application
