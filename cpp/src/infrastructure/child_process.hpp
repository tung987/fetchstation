#pragma once

#include "http_client.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

namespace tf::infrastructure
{

struct ProcessResult
{
    int status{-1};  // 127 if the program is not installed
    std::string output;
};

// Run a helper program in a folder, without a shell, and collect what it
// prints. It is ended when `stop` is set, which throws DownloadStopped.
inline ProcessResult run_process(const std::vector<std::string>& command, const std::filesystem::path& folder,
                                 std::atomic<bool>& stop, std::size_t max_output = 32 * 1024 * 1024)
{
    std::vector<char*> arguments;
    for (const auto& argument : command) arguments.push_back(const_cast<char*>(argument.c_str()));
    arguments.push_back(nullptr);
    int pipe[2];
    if (::pipe2(pipe, O_CLOEXEC) != 0) throw std::runtime_error("Cannot start " + command.front());
    const auto parent = ::getpid();
    const auto child = ::fork();
    if (child < 0)
    {
        ::close(pipe[0]);
        ::close(pipe[1]);
        throw std::runtime_error("Cannot start " + command.front());
    }
    if (child == 0)
    {
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);  // Not left behind if the server crashes
        if (::getppid() != parent) ::_exit(126);
        const int nothing = ::open("/dev/null", O_RDWR);
        ::dup2(nothing, 0);
        ::dup2(pipe[1], 1);
        ::dup2(nothing, 2);
        if (::nice(10) == -1) {}  // The web interface goes first
        if (::chdir(folder.c_str()) != 0) ::_exit(126);
        ::execvp(arguments[0], arguments.data());
        ::_exit(127);
    }
    ::close(pipe[1]);
    ::fcntl(pipe[0], F_SETFL, O_NONBLOCK);
    ProcessResult result;
    bool stopped = false;
    while (true)
    {
        if (stop) { stopped = true; ::kill(child, SIGKILL); break; }
        pollfd entry{pipe[0], POLLIN, 0};
        if (::poll(&entry, 1, 100) <= 0) continue;
        char chunk[65536];
        const auto count = ::read(pipe[0], chunk, sizeof chunk);
        if (count == 0) break;
        if (count < 0) { if (errno == EAGAIN || errno == EINTR) continue; break; }
        if (result.output.size() < max_output) result.output.append(chunk, static_cast<std::size_t>(count));
    }
    ::close(pipe[0]);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    if (stopped) throw DownloadStopped();
    result.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return result;
}

} // namespace tf::infrastructure
