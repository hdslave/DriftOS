#include "base/os/HttpServer.h"

#include "base/os/Time.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace base::os
{
namespace
{
bool equalName(std::string_view a, std::string_view b)
{
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : static_cast<int>(c); };
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&](char x, char y) { return lower(x) == lower(y); });
}

bool retry()
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}
constexpr std::int64_t kTimeout = 3'000'000'000;
// Leave gaps for the two 1 ms RTP streams on the same Ethernet link. One 4 KiB write
// takes about 0.35 ms on a 100 Mb/s link. All clients share the budget, with no catch-up.
constexpr std::size_t kChunk = 4096;
constexpr std::int64_t kInterval = 1'000'000;
} // namespace

std::string_view HttpServer::Request::header(std::string_view name) const
{
    for (auto lines = headers; ! lines.empty();)
    {
        const auto end = lines.find("\r\n");
        if (end == lines.npos)
            break;
        auto line = lines.substr(0, end);
        lines.remove_prefix(end + 2);
        const auto colon = line.find(':');
        if (colon != line.npos && equalName(line.substr(0, colon), name))
        {
            line.remove_prefix(colon + 1);
            while (! line.empty() && (line.front() == ' ' || line.front() == '\t'))
                line.remove_prefix(1);
            return line;
        }
    }
    return {};
}

HttpServer::~HttpServer()
{
    close();
}

void HttpServer::Client::reset()
{
    if (fd >= 0)
        ::close(fd);
    *this = {};
}

void HttpServer::close()
{
    for (auto& c : clients_)
        c.reset();
    if (listener_ >= 0)
        ::close(listener_);
    listener_ = -1;
    nextBulk_ = 0;
}

bool HttpServer::listen(Ipv4 address, std::uint16_t portNumber)
{
    close();
    if (address == Ipv4::any())
        return false;
    listener_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener_ < 0)
        return false;
    const int one = 1;
    ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(portNumber);
    std::memcpy(&local.sin_addr.s_addr, address.octets.data(), 4);
    if (::bind(listener_, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == 0 &&
        ::listen(listener_, static_cast<int>(clients_.size())) == 0)
        return true;
    close();
    return false;
}

std::uint16_t HttpServer::port() const noexcept
{
    sockaddr_in local{};
    socklen_t n = sizeof(local);
    if (listener_ < 0 || ::getsockname(listener_, reinterpret_cast<sockaddr*>(&local), &n) != 0)
        return 0;
    return ntohs(local.sin_port);
}

bool HttpServer::Client::receive(const Handler& handle)
{
    char bytes[4096];
    const auto n = ::recv(fd, bytes, sizeof(bytes), 0);
    if (n <= 0)
        return n < 0 && retry();
    if (held)
        return false; // nothing may follow a request before its reply
    request.append(bytes, static_cast<std::size_t>(n));
    if (request.size() > 8192)
        return false;
    const std::string_view data(request);
    const auto end = data.find("\r\n\r\n");
    if (end == data.npos)
        return true;
    if (end + 4 != data.size())
        return false;
    since = monotonicNs();
    expires = since + kTimeout; // a held request has the whole timeout from its arrival
    return answer(handle);
}

bool HttpServer::Client::answer(const Handler& handle)
{
    const std::string_view data(request);
    const auto line = data.substr(0, data.find("\r\n"));
    const auto space = line.find(' ');
    if (space == line.npos || ! line.ends_with(" HTTP/1.1") || line.size() <= space + 10)
        return false;
    Request req{line.substr(0, space), line.substr(space + 1, line.size() - space - 10), data.substr(line.size() + 2),
                since};
    // One empty request at a time. Reject ambiguous framing, including duplicate lengths.
    bool length = false;
    for (auto lines = req.headers; lines.size() > 2;)
    {
        const auto field = lines.substr(0, lines.find("\r\n"));
        const auto colon = field.find(':');
        if (colon == field.npos || field.find_first_of(" \t") < colon)
            return false;
        const auto name = field.substr(0, colon);
        if (equalName(name, "Transfer-Encoding"))
            return false;
        if (equalName(name, "Content-Length"))
        {
            if (length || req.header("Content-Length") != "0")
                return false;
            length = true;
        }
        lines.remove_prefix(field.size() + 2);
    }
    auto reply = handle(req);
    held = ! reply;
    if (held)
        return true;
    response = std::move(*reply);
    request.clear();
    sent = 0;
    expires = monotonicNs() + kTimeout;
    return ! response.empty();
}

bool HttpServer::Client::send(std::int64_t& nextBulk)
{
    const auto n = ::send(fd, response.data() + sent, std::min(kChunk, response.size() - sent), MSG_NOSIGNAL);
    if (n <= 0)
        return n < 0 && retry();
    if (response.size() > kChunk)
        nextBulk = monotonicNs() + kInterval;
    sent += static_cast<std::size_t>(n);
    if (sent == response.size())
    {
        response.clear();
        expires = monotonicNs() + kTimeout;
    }
    return true;
}

void HttpServer::poll(const Handler& handle, int timeoutMs, Event* wake)
{
    // Ask about held requests first: an answer goes out in this same call.
    for (auto& c : clients_)
        if (c.fd >= 0 && c.held && ! c.answer(handle))
            c.reset();
    std::array<pollfd, kClients + 2> fds{};
    fds[0] = {listener_, POLLIN, 0};
    fds[kClients + 1] = {wake != nullptr ? wake->nativeHandle() : -1, POLLIN, 0}; // poll ignores a negative one
    const bool pacing = nextBulk_ > monotonicNs();
    for (std::size_t i = 0; i < clients_.size(); ++i)
    {
        const auto& c = clients_[i];
        fds[i + 1] = {c.fd, static_cast<short>(c.response.empty() ? POLLIN : POLLOUT), 0};
        if (pacing && c.response.size() > kChunk)
        {
            // Do not spin on writable sockets. Keep accepting input and sending short replies.
            fds[i + 1].events = 0;
            if (timeoutMs != 0)
                timeoutMs = 1;
        }
    }
    if (::poll(fds.data(), fds.size(), timeoutMs) < 0)
        return;
    if (fds[kClients + 1].revents & POLLIN)
        wake->consume();
    const auto now = monotonicNs();
    for (std::size_t i = 0; i < clients_.size(); ++i)
    {
        auto& c = clients_[i];
        const auto events = fds[i + 1].revents;
        const bool writable = (events & POLLOUT) && (c.response.size() <= kChunk || now >= nextBulk_);
        if (c.fd >= 0 && (now >= c.expires || (events & (POLLERR | POLLHUP | POLLNVAL)) ||
                          ((events & POLLIN) && ! c.receive(handle)) || (writable && ! c.send(nextBulk_))))
            c.reset();
    }
    if (fds[0].revents & POLLIN)
    {
        const int fd = ::accept4(listener_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0)
            return;
        for (auto& c : clients_)
            if (c.fd < 0)
            {
                // Bound the kernel backlog if the peer stalls. Deliver the final short
                // chunk and panel input replies without waiting for a delayed ACK.
                const int buffer = 2 * static_cast<int>(kChunk), one = 1;
                ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
                ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                c.fd = fd;
                c.expires = now + kTimeout;
                return;
            }
        ::close(fd);
    }
}
} // namespace base::os
