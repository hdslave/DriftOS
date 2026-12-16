// The real listener on an ephemeral loopback port, a software surface and the same GUI as the instrument.
#include "app/GuiHost.h"
#include "app/WebDisplay.h"
#include "base/os/HttpServer.h"
#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsList.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

namespace
{
struct Client
{
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);

    ~Client() { ::close(fd); }

    void connect(const std::string& url)
    {
        REQUIRE(fd >= 0);
        timeval timeout{3, 0};
        REQUIRE(::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) == 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(static_cast<std::uint16_t>(std::stoi(url.substr(url.rfind(':') + 1))));
        REQUIRE(::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
    }

    std::string request(const std::string& path, const std::string& headers = {})
    {
        const std::string bytes = path + " HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n" + headers + "\r\n";
        REQUIRE(::send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(bytes.size()));
        std::string reply;
        for (;;)
        {
            char chunk[8192];
            const auto n = ::recv(fd, chunk, sizeof(chunk), 0);
            REQUIRE(n > 0);
            reply.append(chunk, static_cast<std::size_t>(n));
            const auto split = reply.find("\r\n\r\n");
            if (split == reply.npos)
                continue;
            if (reply.starts_with("HTTP/1.1 204"))
                return reply;
            const auto length = reply.find("Content-Length: ");
            REQUIRE(length != reply.npos);
            if (reply.size() >= split + 4 + std::stoul(reply.substr(length + 16)))
                return reply;
        }
    }
};
} // namespace

TEST_CASE("Web display shares one Ethernet burst across frame requests and still handles input", "[web-display]")
{
    using namespace base::os;
    HttpServer server;
    REQUIRE(server.listen(Ipv4::loopback(), 0));
    const auto url = "http://127.0.0.1:" + std::to_string(server.port());
    const HttpServer::Handler handler = [](const HttpServer::Request& req)
    { return req.path == "/input" ? std::string("ok") : std::string(64 * 1024, 'x'); };
    Client first, second, input;
    for (auto* client : {&first, &second, &input})
    {
        client->connect(url);
        server.poll(handler, 100);
    }
    for (auto* client : {&first, &second, &input})
    {
        const std::string request = client == &input ? "POST /input HTTP/1.1\r\n\r\n" : "POST /frame HTTP/1.1\r\n\r\n";
        REQUIRE(::send(client->fd, request.data(), request.size(), MSG_NOSIGNAL) ==
                static_cast<ssize_t>(request.size()));
    }
    server.poll(handler, 100); // read the three requests
    server.poll(handler, 100); // one write opportunity, even if all sockets are writable
    char bytes[8192];
    REQUIRE(::recv(input.fd, bytes, 2, MSG_WAITALL) == 2);
    CHECK(std::string_view(bytes, 2) == "ok");
    const auto n = ::recv(first.fd, bytes, sizeof(bytes), MSG_DONTWAIT);
    REQUIRE(n > 0);
    CHECK(n <= 4096);
    CHECK(::recv(second.fd, bytes, sizeof(bytes), MSG_DONTWAIT) < 0);
}

TEST_CASE("Web display pairs before sending pixels or operating the GUI", "[web-display]")
{
    using namespace base::os;
    app::WebDisplay web({}, "", 0);
    edit::CommandBus bus;
    app::AppContext context;
    context.webDisplay = &web;
    app::GuiHost host(bus, nullptr, APP_SOURCE_DIR "/resources/atlas", {}, context);
    platform::shared::MemorySurface surface({800, 480});
    double ms = static_cast<double>(monotonicNs()) / 1e6;
    const auto open = [&](std::string_view id)
    {
        REQUIRE(host.shell().open(id));
        for (int i = 0; i < 4; ++i)
            host.frame(surface, ms += 300);
    };
    web.pump(host);
    CHECK(web.code() == "OFF");
    CHECK(web.address().empty());

    // Without a hardware backlight or screen saver, THEME is first and WEB DISPLAY second.
    gui::screens::utility::forgetUtilityFocus();
    open("utility.display");
    using Kind = hal::ControlEvent::Kind;
    host.control({Kind::Turn, hal::Control::Selector, 1}, ++ms);
    host.control({Kind::Press, hal::Control::SelectorPush, 127}, ++ms);
    host.control({Kind::Release, hal::Control::SelectorPush}, ++ms);
    web.pump(host);
    REQUIRE(web.code().starts_with("ON"));
    const auto pin = web.code().substr(web.code().size() - 8);
    const auto until = monotonicNs() + 3'000'000'000;
    while (! web.address().starts_with("http://") && monotonicNs() < until)
        sleepForNs(5'000'000);
    REQUIRE(web.address().starts_with("http://127.0.0.1:"));
    Client browser;
    browser.connect(web.address());
    const auto page = browser.request("GET /");
    REQUIRE(page.starts_with("HTTP/1.1 200"));
    CHECK(page.find("<canvas") != page.npos);
    CHECK(page.find(pin) == page.npos);
    CHECK(browser.request("POST /frame").starts_with("HTTP/1.1 403"));
    CHECK(browser.request("POST /input", "X-Drift-Input: click\r\n").starts_with("HTTP/1.1 403"));
    const std::string auth = "x-drift-code: " + pin + "\r\nX-Drift-Client: browser\r\n";
    REQUIRE(browser.request("POST /frame", auth).starts_with("HTTP/1.1 204"));
    CHECK(browser.request("POST /frame", "X-Drift-Code: " + pin + "\r\nX-Drift-Client: second\r\n")
              .starts_with("HTTP/1.1 409"));

    SECTION("an idle rendered canvas arrives losslessly and an acknowledged frame is skipped")
    {
        std::string ack;
        const auto checkFrame = [&](const platform::shared::MemorySurface& canvas)
        {
            const auto deadline = monotonicNs() + 3'000'000'000;
            std::string frame;
            do
            {
                web.capture(host);
                sleepForNs(5'000'000);
                frame = browser.request("POST /frame", auth + ack);
            } while (frame.starts_with("HTTP/1.1 204") && monotonicNs() < deadline);
            REQUIRE(frame.starts_with("HTTP/1.1 200"));
            const auto body = frame.find("\r\n\r\n") + 4;
            std::vector<unsigned char> rgba(800 * 480 * 4);
            uLongf size = rgba.size();
            REQUIRE(uncompress(rgba.data(), &size, reinterpret_cast<const Bytef*>(frame.data() + body),
                               frame.size() - body) == Z_OK);
            REQUIRE(size == rgba.size());
            bool equal = true;
            for (int y = 0; y < 480; ++y)
                for (int x = 0; x < 800; ++x)
                {
                    const auto* p = rgba.data() + (800 * y + x) * 4;
                    const auto rgb = static_cast<unsigned>(p[0] << 16 | p[1] << 8 | p[2]);
                    const auto expected = canvas.pixel(x * canvas.size().width / 800, y * canvas.size().height / 480);
                    equal = equal && rgb == (expected & 0xffffffu) && p[3] == 255;
                }
            CHECK(equal);
            // A newer GUI frame may already exist when the response arrives.
            const auto header = frame.find("X-Drift-Frame: ");
            REQUIRE(header < body);
            ack = frame.substr(header, frame.find("\r\n", header) + 2 - header);
            CHECK(browser.request("POST /frame", auth + ack).starts_with("HTTP/1.1 204"));
        };
        checkFrame(surface);
        // A second, changed frame reuses the compression buffer and scales the desktop canvas.
        platform::shared::MemorySurface desktop({1280, 768});
        REQUIRE(host.shell().open("xyfx"));
        REQUIRE(host.frame(desktop, ms += 300));
        checkFrame(desktop);
        REQUIRE(host.shell().open("utility.display"));
        REQUIRE(host.frame(surface, ms += 300));
        checkFrame(surface);
    }

    SECTION("click, turn, press, drag, release and physical touch takeover reach XY FX")
    {
        open("xyfx");
        const auto input = [&](std::string command, bool valid = true)
        {
            CAPTURE(command);
            const auto response = browser.request("POST /input", auth + "X-Drift-Input: " + command + "\r\n");
            REQUIRE(response.starts_with(valid ? "HTTP/1.1 204" : "HTTP/1.1 400"));
            web.pump(host);
        };
        const auto get = [&](std::string_view key) { return host.router().values().get(key, 0); };
        for (auto invalid : {"down 800 0", "down 0 480", "down -1 10", "turn 0", "turn 99", "up 1 2x", "power"})
            input(invalid, false);
        input("down 75 185");
        input("up 75 185");
        CHECK(get("xy.effect") == 2);
        input("turn -1");
        CHECK(get("xy.effect") == 1);
        input("turn 1");
        CHECK(get("xy.effect") == 2);
        input("click");
        CHECK(get("xy.hold") == 1);
        input("click");
        CHECK(get("xy.hold") == 0);
        input("down 200 300");
        CHECK(get("xy.touch") == 1);
        CHECK(get("xy.x") < 0.2f);
        input("move 500 220");
        CHECK(get("xy.x") > 0.8f);
        input("hold");
        input("up 500 220");
        CHECK(get("xy.touch") == 0);
        input("down 200 300");
        web.localTouch(host, {hal::TouchEvent::Kind::Down});
        CHECK(get("xy.touch") == 0);
        input("down 200 300");
        CHECK(get("xy.touch") == 0);
        // The network worker can enqueue commands during a panel touch whose
        // release is also drained before the next GUI pump.
        REQUIRE(browser.request("POST /input", auth + "X-Drift-Input: down 200 300\r\n").starts_with("HTTP/1.1 204"));
        REQUIRE(browser.request("POST /input", auth + "X-Drift-Input: click\r\n").starts_with("HTTP/1.1 204"));
        web.localTouch(host, {hal::TouchEvent::Kind::Up});
        web.pump(host);
        CHECK(get("xy.touch") == 0);
        CHECK(get("xy.hold") == 0);
        input("down 200 300");
        REQUIRE(get("xy.touch") == 1);
        sleepForNs(1'020'000'000); // browser vanished mid-gesture
        web.pump(host);
        CHECK(get("xy.touch") == 0);
    }
    SECTION("a quick off and on closes the old session before accepting more input")
    {
        open("xyfx");
        REQUIRE(browser.request("POST /input", auth + "X-Drift-Input: down 200 300\r\n").starts_with("HTTP/1.1 204"));
        web.pump(host);
        CHECK(host.router().values().get("xy.touch", 0) == 1);
        REQUIRE(browser.request("POST /input", auth + "X-Drift-Input: click\r\n").starts_with("HTTP/1.1 204"));
        web.toggle();
        web.toggle();
        CHECK(web.code() == "STARTING");
        CHECK(web.address().empty());
        web.pump(host);
        CHECK(web.code().starts_with("ON"));
        CHECK(host.router().values().get("xy.touch", 0) == 0);
        CHECK(host.router().values().get("xy.hold", 0) == 0);
        char byte;
        CHECK(::recv(browser.fd, &byte, 1, 0) == 0);
        return;
    }
    const std::string wrong = "X-Drift-Client: other\r\nX-Drift-Code: 00000000\r\n";
    CHECK(browser.request("POST /frame", wrong).starts_with("HTTP/1.1 403"));
    CHECK(browser.request("POST /frame", wrong).starts_with("HTTP/1.1 429"));

    REQUIRE(host.router().command({"system.webDisplay"}));
    web.pump(host);
    CHECK(web.code() == "OFF");
    CHECK(web.address().empty());
    char c;
    CHECK(::recv(browser.fd, &c, 1, 0) == 0);
}
