#pragma once

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <system_error>

namespace tf::application
{

// Moves and renames files and folders without ever replacing what is there.
struct FileMover
{
    static std::error_code rename(const std::filesystem::path& source, const std::filesystem::path& target)
    {
        if (::renameat2(AT_FDCWD, source.c_str(), AT_FDCWD, target.c_str(), RENAME_NOREPLACE) == 0) return {};
        if (errno != EINVAL && errno != ENOSYS) return {errno, std::generic_category()};
        // Some file systems do not offer that; look first instead.
        std::error_code error;
        if (std::filesystem::symlink_status(target, error).type() != std::filesystem::file_type::not_found)
            return std::make_error_code(std::errc::file_exists);
        error.clear();
        std::filesystem::rename(source, target, error);
        return error;
    }

    static std::string explain(const std::error_code& error)
    {
        if (!error) return {};
        if (error == std::errc::file_exists || error == std::errc::directory_not_empty) return "There is already something with that name.";
        if (error == std::errc::no_such_file_or_directory) return "It is no longer there. Reload the page.";
        if (error == std::errc::cross_device_link) return "That folder is on another disk, and moving between disks is not supported.";
        if (error == std::errc::permission_denied || error == std::errc::operation_not_permitted || error == std::errc::read_only_file_system)
            return "The server is not allowed to change that folder.";
        if (error == std::errc::filename_too_long) return "That name is too long.";
        if (error == std::errc::invalid_argument) return "A folder cannot be moved into itself.";
        return error.message();
    }

    // Whether a path is a folder or anything in it.
    static bool within(const std::filesystem::path& path, const std::filesystem::path& folder)
    {
        const auto relative = path.lexically_relative(folder);
        return !relative.empty() && *relative.begin() != "..";
    }
};

} // namespace tf::application
