#pragma once

#include "html_templates.hpp"

#include <string>

namespace tf::infrastructure::web
{

// The style sheet and page script, from web/static
class StaticAssetServer
{
public:
    std::string serve_css() const { return WebFiles::read("static/css/style.css"); }
    std::string serve_sse_client() const { return WebFiles::read("static/js/sse-client.js"); }
};

} // namespace tf::infrastructure::web
