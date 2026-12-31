#pragma once

#include "html_templates.hpp"

#include <string>

namespace tf::infrastructure::web
{

// The style sheet, page script and pictures, from web/static
class StaticAssetServer
{
public:
    std::string serve_css() const { return WebFiles::read("static/css/style.css"); }
    std::string serve_sse_client() const { return WebFiles::read("static/js/sse-client.js"); }
    // `name` must not come from a visitor.
    std::string serve_image(const std::string& name) const { return WebFiles::read("static/img/" + name); }
};

} // namespace tf::infrastructure::web
