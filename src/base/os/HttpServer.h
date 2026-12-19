// Small IPv4 HTTP listener for a local control surface. Single worker thread.
// Each poll handles bounded, nonblocking work. No request bodies or pipelining.
// A handler may hold a request (a long poll): poll() asks it again on every later call until it answers.
#pragma once

#include "base/os/Event.h"
#include "base/os/Socket.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace base::os
{
class HttpServer
{
public:
    struct Request
    {
        std::string_view method, path, headers;
        std::int64_t since = 0; // monotonicNs() when the request arrived (the same while it is held)
        std::string_view header(std::string_view name) const;
    };
    // The whole reply, or nullopt to hold the request and be asked again. An empty reply closes the connection.
    using Handler = std::function<std::optional<std::string>(const Request&)>;

    HttpServer() = default;
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;
    bool listen(Ipv4 address, std::uint16_t port);
    void close();
    // Waits up to timeoutMs for the clients, or until another thread signals wake, which it consumes.
    void poll(const Handler& handle, int timeoutMs, Event* wake = nullptr);
    std::uint16_t port() const noexcept;

private:
    struct Client
    {
        int fd = -1;
        std::string request, response;
        std::size_t sent = 0;
        std::int64_t expires = 0, since = 0;
        bool held = false;
        void reset();
        bool receive(const Handler& handle);
        bool answer(const Handler& handle);
        bool send(std::int64_t& nextBulk);
    };
    int listener_ = -1;
    std::int64_t nextBulk_ = 0;
    static constexpr std::size_t kClients = 8;
    std::array<Client, kClients> clients_;
};
} // namespace base::os
