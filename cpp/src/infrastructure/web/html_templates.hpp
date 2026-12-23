#pragma once

#include <json/json.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tf::infrastructure::web
{

// Reads the files in web/: HTML templates, CSS and JavaScript. A changed file
// is read again on the next request, so pages can be edited while running.
class WebFiles
{
public:
    // An empty path searches beside the program: ../share/fetchstation/web when
    // installed, ../../web when started from the build directory.
    static void set_root(const std::filesystem::path& path)
    {
        const std::lock_guard lock(mutex());
        root() = path.empty() ? find_root() : path;
        files().clear();
        if (!std::filesystem::is_regular_file(root() / "templates/layout.html"))
            throw std::runtime_error("The web files (templates and styles) were not found in " +
                                     (root().empty() ? "their usual places" : root().string()));
    }

    static std::string read(const std::string& name)
    {
        const std::lock_guard lock(mutex());
        if (root().empty()) root() = find_root();
        const auto path = root() / name;
        std::error_code error;
        const auto modified = std::filesystem::last_write_time(path, error);
        auto& file = files()[name];
        if (!error && file.loaded && file.modified == modified) return file.text;
        std::ifstream input(path, std::ios::binary);
        if (error || !input) throw std::runtime_error("Cannot read web file " + path.string());
        file = {std::string(std::istreambuf_iterator<char>(input), {}), modified, true};
        return file.text;
    }

    static void flush()
    {
        const std::lock_guard lock(mutex());
        files().clear();
    }

private:
    struct File
    {
        std::string text;
        std::filesystem::file_time_type modified{};
        bool loaded{};
    };

    static std::filesystem::path find_root()
    {
        std::error_code error;
        const auto program = std::filesystem::read_symlink("/proc/self/exe", error).parent_path();
        for (const auto* place : {"../share/fetchstation/web", "../../web"})
        {
            const auto path = (program / place).lexically_normal();
            if (std::filesystem::is_regular_file(path / "templates/layout.html", error)) return path;
        }
        return {};
    }

    static std::mutex& mutex() { static std::mutex value; return value; }
    static std::filesystem::path& root() { static std::filesystem::path value; return value; }
    static std::map<std::string, File>& files() { static std::map<std::string, File> value; return value; }
};

// Fills in the templates in web/templates. The syntax is a part of Mustache:
//
//   {{name}}                 the value, escaped for HTML
//   {{{name}}}               the value as it is, for HTML that is already safe
//   {{json name}}            the value as JSON, safe inside <script>
//   {{#name}}...{{/name}}    once for each item of a list, or once if the value
//                            is not empty, false or 0
//   {{^name}}...{{/name}}    only if the value is missing, empty, false or 0
//   {{> file}}               another template
//
// Inside a list, names are looked up in the item first and then outside it.
class HtmlTemplates
{
public:
    static std::string render(const std::string& name, const Json::Value& data)
    {
        std::string output;
        Context context{&data};
        render_text(name, WebFiles::read("templates/" + name + ".html"), context, output);
        return output;
    }

    static std::string escape(const std::string& text)
    {
        std::string result;
        result.reserve(text.size());
        for (const char c : text)
            switch (c)
            {
                case '&': result += "&amp;"; break;
                case '<': result += "&lt;"; break;
                case '>': result += "&gt;"; break;
                case '"': result += "&quot;"; break;
                case '\'': result += "&#39;"; break;
                default: result += c;
            }
        return result;
    }

    static std::string script_json(const Json::Value& value)
    {
        Json::StreamWriterBuilder writer;
        writer["indentation"] = "";
        std::string result;
        for (const char c : Json::writeString(writer, value))
            if (c == '<') result += "\\u003c";  // Must not end the script element
            else result += c;
        return result;
    }

private:
    using Context = std::vector<const Json::Value*>;

    struct Tag
    {
        char kind{};  // '=' value, '{' unescaped, 'j' JSON, or one of # ^ / >
        std::string name;
        std::size_t begin{}, end{};
    };

    // The next tag. Braces that do not form one, as in scripts, are plain text.
    static bool next_tag(const std::string& text, std::size_t from, Tag& tag)
    {
        for (auto begin = text.find("{{", from); begin != std::string::npos; begin = text.find("{{", begin + 1))
        {
            auto at = begin + 2;
            char kind = '=';
            if (at < text.size() && std::string_view("{#^/>").find(text[at]) != std::string_view::npos) kind = text[at++];
            const auto skip = [&] { while (at < text.size() && text[at] == ' ') ++at; };
            skip();
            if (kind == '=' && text.compare(at, 5, "json ") == 0) { kind = 'j'; at += 5; skip(); }
            const auto name = at;
            while (at < text.size() && (std::isalnum(static_cast<unsigned char>(text[at])) ||
                                        text[at] == '_' || text[at] == '.' || text[at] == '/')) ++at;
            const auto name_end = at;
            skip();
            const std::string_view close = kind == '{' ? "}}}" : "}}";
            if (name_end == name || text.compare(at, close.size(), close) != 0) continue;
            tag = {kind, text.substr(name, name_end - name), begin, at + close.size()};
            return true;
        }
        return false;
    }

    static const Json::Value* find(const Context& context, const std::string& name)
    {
        if (name == ".") return context.back();
        for (auto item = context.rbegin(); item != context.rend(); ++item)
            if ((*item)->isObject() && (*item)->isMember(name)) return &(**item)[name];
        return nullptr;
    }

    static bool truthy(const Json::Value* value)
    {
        if (!value || value->isNull()) return false;
        if (value->isString()) return !value->asString().empty();
        if (value->isArray() || value->isObject()) return !value->empty();
        return value->asBool();
    }

    static void render_text(const std::string& file, const std::string& text, Context& context, std::string& output)
    {
        std::size_t at = 0;
        Tag tag;
        while (next_tag(text, at, tag))
        {
            output.append(text, at, tag.begin - at);
            at = tag.end;
            if (tag.kind == '>')
            {
                render_text(tag.name, WebFiles::read("templates/" + tag.name + ".html"), context, output);
                continue;
            }
            const auto* value = find(context, tag.name);
            if (tag.kind == '#' || tag.kind == '^')
            {
                const auto end = section_end(file, text, tag);
                const auto body = text.substr(tag.end, end.begin - tag.end);
                at = end.end;
                if (truthy(value) != (tag.kind == '#')) continue;
                if (tag.kind == '^') render_text(file, body, context, output);
                else if (value->isArray())
                    for (const auto& item : *value) render_in(file, body, context, item, output);
                else render_in(file, body, context, *value, output);
                continue;
            }
            if (tag.kind == '/') fail(file, "{{/" + tag.name + "}} has no beginning");
            if (!value) fail(file, "there is no value named \"" + tag.name + "\"");
            if (tag.kind == 'j') output += script_json(*value);
            else if (value->isArray() || value->isObject()) fail(file, "\"" + tag.name + "\" is not a single value");
            else output += tag.kind == '{' ? value->asString() : escape(value->asString());
        }
        output.append(text, at, std::string::npos);
    }

    static void render_in(const std::string& file, const std::string& body, Context& context,
                          const Json::Value& item, std::string& output)
    {
        context.push_back(&item);
        render_text(file, body, context, output);
        context.pop_back();
    }

    static Tag section_end(const std::string& file, const std::string& text, const Tag& start)
    {
        int depth = 1;
        Tag tag;
        for (auto at = start.end; next_tag(text, at, tag); at = tag.end)
        {
            if (tag.name != start.name) continue;
            if (tag.kind == '#' || tag.kind == '^') ++depth;
            else if (tag.kind == '/' && --depth == 0) return tag;
        }
        fail(file, "{{" + std::string(1, start.kind) + start.name + "}} is not closed");
    }

    [[noreturn]] static void fail(const std::string& file, const std::string& problem)
    {
        throw std::runtime_error("Template " + file + ".html: " + problem);
    }
};

} // namespace tf::infrastructure::web
