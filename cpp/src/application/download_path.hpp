#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace tf::application
{

// Resolves a requested destination to a path inside the download root, or
// nullopt if it would land outside it, including through ".." or symlinks.
//
// Empty and relative paths are taken from the root. "/downloads" is the name
// the UI and existing clients use for the root wherever it is configured, so it
// maps to the root rather than to a literal top-level directory.
inline std::optional<std::string> resolve_download_path(
    const std::filesystem::path& root, const std::string& requested)
{
    namespace fs = std::filesystem;
    if (requested.find('\0') != std::string::npos) return std::nullopt;

    std::error_code ec;
    const auto absolute_root = fs::absolute(root, ec);
    if (ec) return std::nullopt;
    const auto base = fs::weakly_canonical(absolute_root / "", ec).lexically_normal();
    if (ec) return std::nullopt;

    const auto inside = [&](const fs::path& candidate) -> std::optional<fs::path> {
        std::error_code error;
        const auto resolved = fs::weakly_canonical(candidate, error);
        if (error) return std::nullopt;
        const auto relative = resolved.lexically_relative(base);
        if (relative.empty() || *relative.begin() == "..") return std::nullopt;
        return resolved;
    };

    const fs::path path(requested);
    auto resolved = inside(path.is_absolute() ? path : base / path);
    if (!resolved && (requested == "/downloads" || requested.starts_with("/downloads/")))
        resolved = inside(base / path.lexically_relative("/downloads"));
    if (!resolved) return std::nullopt;

    // The fetch engine treats a last component containing a dot as a file name
    // unless it ends in a slash, so keep directories unambiguous.
    std::string result = resolved->string();
    if (!result.ends_with('/') && (requested.ends_with('/') || fs::is_directory(*resolved, ec)))
        result += '/';
    return result;
}

} // namespace tf::application
