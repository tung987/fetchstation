#pragma once

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace tf::infrastructure
{

// Writes and deletes a small file, because the permissions alone do not tell
// whether this server may write: they can be for another user, and a network
// share or a read-only disk has rules of its own.
// Returns the reason why it does not work, or an empty string if it does.
inline std::string write_problem(const std::filesystem::path& directory)
{
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) return ec ? ec.message() : "Not a folder";
    std::string name = (directory / ".fetchstation-check-XXXXXX").string();
    const int file = ::mkstemp(name.data());
    if (file < 0) return std::strerror(errno);
    int error = ::write(file, "test", 4) == 4 ? 0 : (errno ? errno : EIO);
    // Some network shares report a failed write only here.
    if (::close(file) != 0 && !error) error = errno;
    if (::unlink(name.c_str()) != 0 && !error) error = errno;
    return error ? std::strerror(error) : "";
}

} // namespace tf::infrastructure
