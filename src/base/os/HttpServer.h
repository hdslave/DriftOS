// Small IPv4 HTTP listener for a local control surface. Single worker thread.
// Each poll handles bounded, nonblocking work. No request bodies or pipelining.
#pragma once

#include "base/os/Socket.h"

#include <array>
#include <functional>
#include <string_view>

namespace base::os
{
class HttpServer
{
public:
    struct Request
    {
        std::string_view method, path, headers;
        std::string_view header(std::string_view name) const;
    };
    using Handler = std::function<std::string(const Request&)>;

    HttpServer() = default;
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;
    bool listen(Ipv4 address, std::uint16_t port);
    void close();
    void poll(const Handler& handle, int timeoutMs);
    std::uint16_t port() const noexcept;

private:
    struct Client
    {
        int fd = -1;
        std::string request, response;
        std::size_t sent = 0;
        std::int64_t expires = 0;
        void reset();
        bool receive(const Handler& handle);
        bool send(std::int64_t& nextBulk);
    };
    int listener_ = -1;
    std::int64_t nextBulk_ = 0;
    static constexpr std::size_t kClients = 8;
    std::array<Client, kClients> clients_;
};
} // namespace base::os
