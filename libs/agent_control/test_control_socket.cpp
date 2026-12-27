// Stopping the control socket while a client is connected. The client says
// nothing and does not leave, as an MCP server between two calls.

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <string>
#include <string_view>

#include "agent_control/control_socket.h"

namespace
{

using agent_control::ControlSocket;

int failures = 0;

void check(bool ok, const char* what)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

std::string socketPath(const char* name)
{
    return "/tmp/agent_control_test_" + std::to_string(::getpid()) + "_" + name + ".sock";
}

int connectTo(const std::string& path)
{
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    check(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "connects");
    return fd;
}

void sendLine(int fd, std::string_view line)
{
    check(::send(fd, line.data(), line.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(line.size()), "sends");
}

// Everything up to the other end's close.
std::string readAll(int fd)
{
    std::string all;
    std::array<char, 256> chunk{};
    for (ssize_t n = 0; (n = ::recv(fd, chunk.data(), chunk.size(), 0)) > 0;)
    {
        all.append(chunk.data(), static_cast<std::size_t>(n));
    }
    return all;
}

// A stop() that hangs cannot be cancelled, so the process ends there.
void finishes(const std::future<void>& stopping)
{
    if (stopping.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
    {
        std::fprintf(stderr, "FAIL: stop() did not return with a client connected\n");
        std::_Exit(1);
    }
}

void anIdleClientDoesNotHoldItUp()
{
    ControlSocket socket([](std::string_view line) { return std::string(line); });
    check(socket.start(socketPath("idle")), "starts");
    const int fd = connectTo(socket.socketPath());
    sendLine(fd, "hello\n");
    std::array<char, 6> reply{};
    check(::recv(fd, reply.data(), reply.size(), MSG_WAITALL) == 6, "answers");

    finishes(std::async(std::launch::async, [&] { socket.stop(); }));
    check(readAll(fd).empty(), "and the client sees it close");
    ::close(fd);
}

void anAnswerBeingMadeIsSent()
{
    std::promise<void> asked;
    std::promise<void> answer;
    ControlSocket socket(
        [&](std::string_view)
        {
            asked.set_value();
            answer.get_future().wait();
            return std::string("done");
        });
    check(socket.start(socketPath("busy")), "starts");
    const int fd = connectTo(socket.socketPath());
    sendLine(fd, "work\n");
    asked.get_future().wait();

    const std::future<void> stopping = std::async(std::launch::async, [&] { socket.stop(); });
    check(stopping.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout, "waits for the answer");
    answer.set_value();
    finishes(stopping);
    check(readAll(fd) == "done\n", "the answer arrives");
    ::close(fd);
}

}  // namespace

int main()
{
    anIdleClientDoesNotHoldItUp();
    anAnswerBeingMadeIsSent();
    return failures == 0 ? 0 : 1;
}
