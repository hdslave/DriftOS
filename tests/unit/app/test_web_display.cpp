// The real listener on an ephemeral loopback port, a software surface and the same GUI as the instrument.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/WebDisplay.h"
#include "app/WebDisplayFrame.h"
#include "base/os/Event.h"
#include "base/os/HttpServer.h"
#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/widgets/Dialog.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <utility>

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

    std::string request(const std::string& path, const std::string& headers = {}, const std::string& host = "localhost")
    {
        const std::string bytes = path + " HTTP/1.1\r\n" + (host.empty() ? host : "Host: " + host + "\r\n") +
                                  "Content-Length: 0\r\n" + headers + "\r\n";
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
std::string header(const std::string& reply, const std::string& name)
{
    const auto at = reply.find("\r\n" + name + ": ");
    if (at == reply.npos || at > reply.find("\r\n\r\n"))
        return {};
    const auto from = at + name.size() + 4;
    return reply.substr(from, reply.find("\r\n", from) - from);
}

// The capture's pixels, sized for w x h of the layout.
template <class T>
T* fill(gui::FrameCapture& c, int w, int h, gui::FrameCapture::Layout layout)
{
    c.prepare(w, h, layout);
    return reinterpret_cast<T*>(c.words.data());
}

// A 5:6:5 capture bottom row first, and the same pixels as the wire image (top row first) that should come of it.
gui::FrameCapture capture565(int w, int h, std::vector<std::uint8_t>& topDown)
{
    gui::FrameCapture c;
    auto* bytes = fill<unsigned char>(c, w, h, gui::FrameCapture::Layout::Rgb565BottomUp);
    topDown.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 2, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const auto v = static_cast<unsigned>((x * 7 + y * 13) & 0xFFFF);
            auto* source = bytes + (static_cast<std::size_t>(h - 1 - y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x)) * 2;
            auto* wire = topDown.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                           static_cast<std::size_t>(x)) * 2;
            source[0] = wire[0] = static_cast<std::uint8_t>(v);
            source[1] = wire[1] = static_cast<std::uint8_t>(v >> 8);
        }
    return c;
}
} // namespace

TEST_CASE("Web display answers a browser that opened it by address, never by another name", "[web-display]")
{
    using app::web::ownHost;
    for (const auto* host : {"169.254.43.150:8080", "192.168.1.20:8080", "10.0.0.7", "127.0.0.1:41234", "localhost",
                             "localhost:8080"})
    {
        INFO(host);
        CHECK(ownHost(host));
    }
    for (const auto* host : {"", "rebind.example", "rebind.example:8080", "192.168.1.20.example:8080", "localhost.example",
                             "192.168.1:8080", "192.168.1.256:8080", "192.168.1.20:", "192.168.1.20:99999",
                             "192.168.1.20:8080 ", "192.168.1.+2:8080", "[::1]:8080", ":8080", "192.168.1.20:80:80"})
    {
        INFO(host);
        CHECK_FALSE(ownHost(host));
    }
}

TEST_CASE("Web display frames: the unit's 16-bit capture goes out as its own pixels, the right way up", "[web-display]")
{
    using namespace app::web;
    std::vector<std::uint8_t> expected;
    auto capture = capture565(kWidth, kHeight, expected);
    FrameEncoder encoder;
    const auto& image = encoder.image();
    REQUIRE(encoder.update(capture, false) == kTiles);
    CHECK(encoder.wire() == Wire::Rgb565);
    CHECK(image == expected);
    // A short capture is refused.
    capture.words.resize(capture.words.size() - 1);
    CHECK(encoder.update(capture, false) == -1);
    CHECK(image == expected);
}

TEST_CASE("Web display frames: RGBA and desktop captures become 800 x 480 RGBA, cropped to the canvas", "[web-display]")
{
    using namespace app::web;
    using Layout = gui::FrameCapture::Layout;
    FrameEncoder encoder;
    const auto& image = encoder.image();
    const auto at = [&](int x, int y)
    {
        const auto* p = image.data() + (static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x)) * 4;
        return std::array<int, 4> {p[0], p[1], p[2], p[3]};
    };

    // GLES on the panel: RGBA bytes, bottom row first.
    gui::FrameCapture rgba;
    auto* bytes = fill<unsigned char>(rgba, kWidth, kHeight, Layout::Rgba8888BottomUp);
    for (int i = 0; i < kWidth * kHeight; ++i)
    {
        const int x = i % kWidth, y = kHeight - 1 - i / kWidth;
        bytes[i * 4] = static_cast<unsigned char>(x);
        bytes[i * 4 + 1] = static_cast<unsigned char>(y);
        bytes[i * 4 + 2] = static_cast<unsigned char>(x ^ y);
        bytes[i * 4 + 3] = 0; // the driver's alpha is not shown
    }
    REQUIRE(encoder.update(rgba, false) == kTiles);
    CHECK(encoder.wire() == Wire::Rgba);
    REQUIRE(image.size() == imageBytes(Wire::Rgba));
    for (const auto& [x, y] :
         std::initializer_list<std::pair<int, int>> {{0, 0}, {799, 0}, {0, 479}, {123, 456}, {799, 479}})
    {
        CAPTURE(x, y);
        CHECK(at(x, y) == std::array<int, 4> {x & 255, y & 255, (x ^ y) & 255, 255});
    }

    // A refilled band at the bottom, including a translucent pixel. The unchanged top row stays in place.
    std::ranges::fill(rgba.changed, std::uint8_t {0});
    rgba.changed.back() = 1;
    bytes[0] = 83;
    bytes[3] = 65;
    bytes[(kHeight - 1) * kWidth * 4] = 19; // unmarked
    REQUIRE(encoder.update(rgba, true) == 1);
    CHECK(at(0, 479) == std::array<int, 4> {83, 223, 223, 255});
    CHECK(at(0, 0) == std::array<int, 4> {0, 0, 0, 255});
    REQUIRE(encoder.update(rgba, false) == kTiles); // new viewer, even if the buffer is reused
    CHECK(at(0, 0) == std::array<int, 4> {19, 0, 0, 255});

    gui::FrameCapture native;
    native.prepare(kWidth, kHeight, Layout::Xrgb8888);
    native.words.front() = 0x7F83B901u;
    native.words.back() = 0x00F981ACu;
    native.markWhole();
    REQUIRE(encoder.update(native, true) == kTiles);
    CHECK(at(0, 0) == std::array<int, 4> {131, 185, 1, 255});
    CHECK(at(799, 479) == std::array<int, 4> {249, 129, 172, 255});

    // A letterboxed desktop window, 1000 x 480: its centred 800 x 480, pixel for pixel.
    gui::FrameCapture desktop;
    auto* words = fill<std::uint32_t>(desktop, 1000, 480, Layout::Xrgb8888);
    for (int y = 0; y < 480; ++y)
        for (int x = 0; x < 1000; ++x)
            words[y * 1000 + x] = static_cast<std::uint32_t>((x & 255) << 16 | (y & 255) << 8 | (x >> 8));
    REQUIRE(encoder.update(desktop, false) == kTiles);
    CHECK(encoder.wire() == Wire::Rgba);
    CHECK(at(0, 0) == std::array<int, 4> {100, 0, 0, 255});
    CHECK(at(799, 479) == std::array<int, 4> {899 & 255, 479 & 255, 899 >> 8, 255});

    // A 16-bit window of another size is expanded the way the page expands 5:6:5 (bit replication).
    gui::FrameCapture small;
    auto* halves = fill<unsigned char>(small, 400, 240, Layout::Rgb565BottomUp);
    for (int i = 0; i < 400 * 240; ++i)
    {
        halves[i * 2] = 0x1F;     // 0x841F: red 16, green 32, blue 31
        halves[i * 2 + 1] = 0x84;
    }
    REQUIRE(encoder.update(small, false) == kTiles);
    CHECK(encoder.wire() == Wire::Rgba);
    CHECK(at(10, 10) == std::array<int, 4> {16 << 3 | 16 >> 2, 32 << 2 | 32 >> 4, 255, 255});
}

TEST_CASE("Web display frames: a refilled capture is converted and compared only in the bands it wrote",
          "[web-display]")
{
    using namespace app::web;
    std::vector<std::uint8_t> expected, tiles;
    auto capture = capture565(kWidth, kHeight, expected);
    capture.markWhole();
    FrameEncoder encoder;
    const auto& image = encoder.image();
    REQUIRE(encoder.update(capture, true) == kTiles); // no previous frame
    REQUIRE(image == expected);
    const auto base = image;
    // The renderer rewrote bands 3 and 29 and marks them. Band 10's bytes change too, unmarked, so they stay as they
    // were converted (a renderer leaves a band unmarked only when it holds what it held at the last fill).
    auto* bytes = reinterpret_cast<unsigned char*>(capture.words.data());
    const auto at = [](int y) { return (static_cast<std::size_t>(y) * kWidth + 3) * 2; }; // pixel (3, y) of a row
    for (const int y : {3 * kTile + 5, 29 * kTile + 15, 10 * kTile})
        bytes[at(kHeight - 1 - y)] ^= 0x5A;
    std::ranges::fill(capture.changed, std::uint8_t {0});
    capture.changed[3] = capture.changed[29] = 1;
    REQUIRE(encoder.update(capture, true) == 2);
    auto want = base;
    for (const int y : {3 * kTile + 5, 29 * kTile + 15})
        want[at(y)] ^= 0x5A;
    CHECK(image == want);
    auto viewer = base;
    REQUIRE(applyTiles(encoder.wire(), encoder.tiles().data(), encoder.tiles().size(), viewer));
    CHECK(viewer == want);
    // A viewer that missed the delta gets the complete current image, even without another capture.
    encoder.whole();
    REQUIRE(encoder.tiles().size() == kMaskBytes + want.size());
    viewer.clear();
    REQUIRE(applyTiles(encoder.wire(), encoder.tiles().data(), encoder.tiles().size(), viewer));
    CHECK(viewer == want);
    REQUIRE(encoder.update(capture, true) == 0);

    // A new connection starts with every band, independent of the last refill.
    REQUIRE(encoder.update(capture, false) == kTiles);
    want[at(10 * kTile)] ^= 0x5A;
    CHECK(image == want);

    CHECK(encodeTiles(Wire::Rgb565, image.data(), base.data(), tiles) == 3);
}

TEST_CASE("Web display frames: many partial updates and format switches match full captures", "[web-display]")
{
    using namespace app::web;
    using Layout = gui::FrameCapture::Layout;
    FrameEncoder encoder, reference;
    std::vector<std::uint8_t> viewer;
    for (auto layout : {Layout::Rgb565BottomUp, Layout::Rgba8888BottomUp, Layout::Xrgb8888, Layout::Rgb565BottomUp})
    {
        gui::FrameCapture capture;
        capture.prepare(kWidth, kHeight, layout);
        capture.markWhole();
        const auto stride = capture.words.size() / kTilesY;
        for (int step = 0; step < 20; ++step)
        {
            CAPTURE(static_cast<int>(layout), step);
            for (int i = 0; i < step % 7; ++i)
            {
                const int band = (step * 13 + i * 7) % kTilesY;
                capture.changed[static_cast<std::size_t>(band)] = 1;
                const auto row = layout == Layout::Xrgb8888 ? band : kTilesY - 1 - band;
                const auto x = static_cast<std::size_t>(step * 311 + i * 23) % stride;
                capture.words[static_cast<std::size_t>(row) * stride + x] ^= 0x254872AAu;
            }
            REQUIRE(reference.update(capture, false) == kTiles);
            REQUIRE(encoder.update(capture, true) >= 0);
            if (step == 9)
                encoder.whole();
            REQUIRE(applyTiles(encoder.wire(), encoder.tiles().data(), encoder.tiles().size(), viewer));
            REQUIRE(viewer == reference.image());
            std::ranges::fill(capture.changed, std::uint8_t{0});
        }
    }
}

TEST_CASE("Web display frames: only changed tiles are sent, and applying them rebuilds the frame", "[web-display]")
{
    using namespace app::web;
    for (const auto wire : {Wire::Rgb565, Wire::Rgba})
    {
        CAPTURE(static_cast<int>(wire));
        const auto bpp = static_cast<std::size_t>(bytesPerPixel(wire));
        std::vector<std::uint8_t> base(imageBytes(wire)), next, tiles, viewer;
        for (std::size_t i = 0; i < base.size(); ++i)
            base[i] = static_cast<std::uint8_t>(i * 31 + i / 1600);
        // Whole: every tile, and the viewer gets the frame.
        CHECK(encodeTiles(wire, base.data(), nullptr, tiles) == kTiles);
        CHECK(tiles.size() == kMaskBytes + base.size());
        REQUIRE(applyTiles(wire, tiles.data(), tiles.size(), viewer));
        CHECK(viewer == base);
        // Nothing changed: no tiles.
        CHECK(encodeTiles(wire, base.data(), base.data(), tiles) == 0);
        CHECK(tiles.size() == kMaskBytes);
        // One byte at (17, 33): tile 2 * 50 + 1 = 101. One at the last pixel: the last tile.
        next = base;
        next[(33 * kWidth + 17) * bpp] ^= 0x40;
        next[next.size() - 1] ^= 1;
        CHECK(encodeTiles(wire, next.data(), base.data(), tiles) == 2);
        CHECK(tiles.size() == kMaskBytes + 2 * kTile * kTile * bpp);
        CHECK(tiles[101 / 8] == 1 << (101 % 8));
        CHECK(tiles[(kTiles - 1) / 8] == 1 << ((kTiles - 1) % 8));
        REQUIRE(applyTiles(wire, tiles.data(), tiles.size(), viewer));
        CHECK(viewer == next);
        // A size that disagrees with the mask is refused, and the viewer's image is left alone.
        tiles.pop_back();
        CHECK_FALSE(applyTiles(wire, tiles.data(), tiles.size(), viewer));
        CHECK(viewer == next);
    }
}

TEST_CASE("Web display's server holds a request until its handler answers, and wakes on an event",
          "[web-display][serial]")
{
    using namespace base::os;
    HttpServer server;
    REQUIRE(server.listen(Ipv4::loopback(), 0));
    static bool ready = false;
    static std::int64_t firstSince = 0;
    ready = false;
    firstSince = 0;
    const HttpServer::Handler handler = [](const HttpServer::Request& req) -> std::optional<std::string>
    {
        if (firstSince == 0)
            firstSince = req.since;
        CHECK(req.since == firstSince); // the same request, asked again
        if (! ready)
            return std::nullopt;
        return std::string("done");
    };
    Event wake;
    REQUIRE(wake.valid());
    Client client;
    client.connect("http://127.0.0.1:" + std::to_string(server.port()));
    server.poll(handler, 100, &wake);
    const std::string request = "POST /frame HTTP/1.1\r\n\r\n";
    REQUIRE(::send(client.fd, request.data(), request.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(request.size()));
    server.poll(handler, 100, &wake); // read and hold
    server.poll(handler, 0, &wake);   // asked again: still held
    char bytes[16];
    CHECK(::recv(client.fd, bytes, sizeof(bytes), MSG_DONTWAIT) < 0);
    // Another thread's signal ends a long wait at once, and is consumed.
    wake.signal();
    const auto start = monotonicNs();
    server.poll(handler, 2000, &wake);
    CHECK(monotonicNs() - start < 500'000'000);
    CHECK(wake.consume() == 0);
    ready = true;
    server.poll(handler, 0, &wake); // answered, then written
    REQUIRE(::recv(client.fd, bytes, 4, MSG_WAITALL) == 4);
    CHECK(std::string_view(bytes, 4) == "done");

    // Bytes sent while a request is held close the connection (no pipelining).
    ready = false;
    firstSince = 0;
    REQUIRE(::send(client.fd, request.data(), request.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(request.size()));
    server.poll(handler, 100, &wake);
    REQUIRE(::send(client.fd, request.data(), request.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(request.size()));
    server.poll(handler, 100, &wake);
    CHECK(::recv(client.fd, bytes, sizeof(bytes), 0) == 0);
}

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

TEST_CASE("Web display capture yields to audio load and new drop reports, then recovers", "[web-display]")
{
    app::web::CaptureCadence cadence;
    constexpr std::int64_t ms = 1'000'000;
    cadence.observe(0, 0.79f, 4, 29); // history from before a viewer connects
    REQUIRE(cadence.acquire(0));
    CHECK_FALSE(cadence.acquire(5 * ms));
    CHECK(cadence.acquire(17 * ms));
    cadence.observe(18 * ms, 0.8f, 4, 29);
    CHECK_FALSE(cadence.acquire(51 * ms));
    CHECK_FALSE(cadence.acquire(84 * ms));
    CHECK(cadence.acquire(117 * ms));

    // No catch-up burst. New drops extend the quiet period, unchanged counters do not.
    cadence.observe(950 * ms, 0.1f, 5, 29);
    CHECK(cadence.acquire(1000 * ms));
    CHECK_FALSE(cadence.acquire(1034 * ms));
    cadence.observe(1900 * ms, 0.1f, 5, 30);
    CHECK(cadence.acquire(2000 * ms));
    CHECK_FALSE(cadence.acquire(2034 * ms));
    CHECK_FALSE(cadence.acquire(2200 * ms)); // repeated loss, still too soon even for 10 Hz
    CHECK_FALSE(cadence.acquire(2499 * ms));
    CHECK(cadence.acquire(2500 * ms));
    cadence.observe(2800 * ms, 0.1f, 5, 30);
    CHECK_FALSE(cadence.acquire(2867 * ms));
    CHECK(cadence.acquire(2900 * ms));
    CHECK(cadence.acquire(2934 * ms));

    // On resuming a hidden tab, drops during the expired lease do not slow down the new viewer.
    cadence.observe(5000 * ms, 0.1f, 7, 31);
    CHECK(cadence.acquire(5000 * ms));
    CHECK(cadence.acquire(5034 * ms));
}

TEST_CASE("Web display connects before sending pixels or operating the GUI", "[web-display][serial]")
{
    using namespace base::os;
    app::WebDisplay web({}, "", 0, 200'000'000); // frame requests wait 0.2 s for a frame here, 1 s on the unit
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
    REQUIRE(web.code() == "ON");
    const auto until = monotonicNs() + 3'000'000'000;
    while (! web.address().starts_with("http://") && monotonicNs() < until)
        sleepForNs(5'000'000);
    REQUIRE(web.address().starts_with("http://127.0.0.1:"));
    // Eight ticks that each have something to draw: all drawn without a viewer, every other one with one.
    const auto drawnOfEight = [&](double tickMs)
    {
        int drawn = 0;
        for (int tick = 0; tick < 8; ++tick)
        {
            REQUIRE(host.shell().open(tick % 2 == 0 ? "xyfx" : "utility.display"));
            drawn += host.frame(surface, ms += tickMs) ? 1 : 0;
        }
        return drawn;
    };
    CHECK_FALSE(web.watching());
    CHECK(drawnOfEight(17) == 8);
    Client browser;
    browser.connect(web.address());
    const auto page = browser.request("GET /");
    REQUIRE(page.starts_with("HTTP/1.1 200"));
    CHECK(page.find("<canvas") != page.npos);
    CHECK(page.find("<form") == page.npos);
    CHECK(page.find("8-digit") == page.npos);
    // Older DriftNet builds check these markers before opening the page.
    CHECK(page.find("X-Drift-Code") != page.npos);
    CHECK(page.find("X-Drift-Client") != page.npos);
    const auto source = page.find("<footer class=\"source\">");
    REQUIRE(source != page.npos);
    CHECK(page.rfind("</section>") < source); // Visible during a session, with the source footer below it.
    CHECK(page.find("@web_display_source_offer@") == page.npos);
    CHECK(browser.request("POST /frame").starts_with("HTTP/1.1 403"));
    CHECK(browser.request("POST /input", "X-Drift-Input: click\r\n").starts_with("HTTP/1.1 403"));
    const std::string auth = "X-Drift-Client: browser\r\n";
    // Another site's name that points here gets neither the page, nor the screen, nor the controls.
    for (const std::string site : {"rebind.example:8080", ""})
    {
        CHECK(browser.request("GET /", {}, site).starts_with("HTTP/1.1 421"));
        CHECK(browser.request("POST /frame", auth, site).starts_with("HTTP/1.1 421"));
        CHECK(browser.request("POST /input", auth + "X-Drift-Input: click\r\n", site).starts_with("HTTP/1.1 421"));
    }
    CHECK_FALSE(web.watching());
    CHECK(browser.request("GET /", {}, web.address().substr(7)).starts_with("HTTP/1.1 200"));
    REQUIRE(browser.request("POST /frame", auth).starts_with("HTTP/1.1 204"));
    CHECK(browser.request("POST /frame", auth + "X-Drift-Code: 12345678\r\n").starts_with("HTTP/1.1 204"));
    CHECK(browser.request("POST /frame", "X-Drift-Client: second\r\n").starts_with("HTTP/1.1 409"));
    // The connected browser watches: the screen and the viewer run at 30 frames a second.
    CHECK(web.watching());
    CHECK(drawnOfEight(17) == 4);
    // A loop running late (each tick 30 ms after the last, as after a heavy frame) is not slowed further: every tick
    // draws.
    CHECK(drawnOfEight(30) == 8);
    CHECK(drawnOfEight(17) == 4);

    SECTION("a paced tick leaves meter peaks for the next displayed frame")
    {
        app::EngineHost engineHost {2, 0, 44100.0};
        edit::CommandBus liveBus;
        app::GuiHost liveGui(liveBus, &engineHost, APP_SOURCE_DIR "/resources/atlas", {}, context);
        REQUIRE(liveGui.frame(surface, ms += 300));
        const auto shown = engineHost.shownFeed().publishes;
        engine::AudioIO io;
        io.frames = engine::kBlockFrames;
        engineHost.engine().process(io);
        REQUIRE(engineHost.feed().publishes != shown);
        REQUIRE(liveGui.shell().open("xyfx"));
        REQUIRE_FALSE(liveGui.frame(surface, ms += 17));
        CHECK(engineHost.shownFeed().publishes == shown);
        REQUIRE(liveGui.frame(surface, ms += 17));
        CHECK(engineHost.shownFeed().publishes == engineHost.feed().publishes);
    }

    SECTION("a one-tick input redraw survives a paced tick")
    {
        open("utility.display");
        CHECK_FALSE(host.frame(surface, ms += 300));
        host.control({Kind::Release, hal::Control::AfsActive}, ms);
        REQUIRE(host.frame(surface, ms));
        host.control({Kind::Release, hal::Control::AfsActive}, ++ms);
        CHECK_FALSE(host.frame(surface, ms += 16));
        REQUIRE_FALSE(host.shell().dirty(ms + 17));
        CHECK(host.frame(surface, ms += 17));
        CHECK_FALSE(host.frame(surface, ms += 34));
    }

    SECTION("the canvas arrives losslessly, whole and then in changed tiles; an acknowledged frame is skipped")
    {
        using namespace app::web;
        std::vector<std::uint8_t> viewer; // the page's copy of the screen
        std::string have = "0";
        // Fetches the next frame, applies it, checks it against the canvas; returns its tile count.
        const auto checkFrame = [&](const platform::shared::MemorySurface& canvas, bool whole)
        {
            const auto deadline = monotonicNs() + 3'000'000'000;
            std::string frame;
            do
            {
                web.capture(host);
                frame = browser.request("POST /frame", auth + "X-Drift-Frame: " + have + "\r\n");
            } while (frame.starts_with("HTTP/1.1 204") && monotonicNs() < deadline);
            REQUIRE(frame.starts_with("HTTP/1.1 200"));
            CHECK(header(frame, "X-Drift-Format") == "rgba"); // the software canvas is 24-bit
            CHECK(header(frame, "X-Drift-Base") == (whole ? "0" : have));
            const auto body = frame.find("\r\n\r\n") + 4;
            std::vector<std::uint8_t> tiles(kMaskBytes + imageBytes(Wire::Rgba));
            uLongf size = tiles.size();
            REQUIRE(uncompress(tiles.data(), &size, reinterpret_cast<const Bytef*>(frame.data() + body),
                               frame.size() - body) == Z_OK);
            const auto previous = viewer;
            REQUIRE(applyTiles(Wire::Rgba, tiles.data(), size, viewer));
            const auto sent = static_cast<int>((size - kMaskBytes) / (kTile * kTile * 4));
            if (! whole)
            {
                // Exactly the tiles that differ from the viewer's frame: none missed (checked below), none repeated.
                int differ = 0;
                for (int i = 0; i < kTiles; ++i)
                {
                    const auto at = static_cast<std::size_t>((i / kTilesX * kTile * 800 + i % kTilesX * kTile) * 4);
                    bool same = true;
                    for (std::size_t r = 0; same && r < kTile; ++r)
                        same = std::memcmp(viewer.data() + at + r * 800 * 4, previous.data() + at + r * 800 * 4,
                                           kTile * 4) == 0;
                    differ += same ? 0 : 1;
                }
                CHECK(sent == differ);
            }
            bool equal = true;
            for (int y = 0; y < 480; ++y)
                for (int x = 0; x < 800; ++x)
                {
                    const auto* p = viewer.data() + (800 * y + x) * 4;
                    const auto rgb = static_cast<unsigned>(p[0] << 16 | p[1] << 8 | p[2]);
                    const auto expected = canvas.pixel(x * canvas.size().width / 800, y * canvas.size().height / 480);
                    equal = equal && rgb == (expected & 0xffffffu) && p[3] == 255;
                }
            CHECK(equal);
            have = header(frame, "X-Drift-Frame");
            REQUIRE(! have.empty());
            // Up to date: the request waits for a newer frame, then 204 since the screen is still.
            const auto asked = monotonicNs();
            CHECK(browser.request("POST /frame", auth + "X-Drift-Frame: " + have + "\r\n").starts_with("HTTP/1.1 204"));
            CHECK(monotonicNs() - asked >= 150'000'000);
            return sent;
        };
        CHECK(checkFrame(surface, true) == kTiles);
        // A changed frame scales the desktop canvas and goes as tiles against the viewer's frame.
        platform::shared::MemorySurface desktop({1280, 768});
        REQUIRE(host.shell().open("xyfx"));
        REQUIRE((host.frame(desktop, ms += 300) || host.frame(desktop, ms += 17))); // one of two ticks draws
        CHECK(checkFrame(desktop, false) > 0);
        // A small change sends a small part of the screen: the focus moves one row down the list, twice (the first
        // frames may still show the page opening).
        open("utility.display");
        checkFrame(surface, false);
        int moved = 0;
        for (int turn = 0; turn < 2; ++turn)
        {
            host.control({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, ms += 300);
            for (int i = 0; i < 4; ++i)
                host.frame(surface, ms += 300); // false once nothing is left to draw
            moved = checkFrame(surface, false);
        }
        CAPTURE(moved);
        CHECK(moved > 0);
        CHECK(moved < kTiles / 4);
        // A viewer that lost the last reply names an older frame and gets the whole newest frame again.
        const auto latest = have;
        have = "0";
        CHECK(checkFrame(surface, true) == kTiles);
        CHECK(have == latest);
    }

    SECTION("the unit's captures, refilled band by band, reach the viewer pixel for pixel")
    {
        using namespace app::web;
        std::string have = "0";
        std::vector<std::uint8_t> viewer, expected(imageBytes(Wire::Rgb565)); // the page's copy; the screen (top-down)
        const auto request = [&]
        {
            const auto deadline = monotonicNs() + 3'000'000'000;
            std::string frame;
            do
                frame = browser.request("POST /frame", auth + "X-Drift-Frame: " + have + "\r\n");
            while (frame.starts_with("HTTP/1.1 204") && monotonicNs() < deadline);
            REQUIRE(frame.starts_with("HTTP/1.1 200"));
            return frame;
        };
        have = header(request(), "X-Drift-Frame"); // the GUI's own frame, captured when the browser connected
        // A renderer's refill of the session's buffer: only the bands listed are written and marked, the rest of the
        // buffer holding the frame already (an empty list: nothing drawn since the last fill).
        std::uint64_t frameNumber = 1'000;
        std::int64_t readAt = 0; // when the last refill's capture was granted
        const auto refill = [&](const std::vector<int>& bands, int seed, bool waitForGate = true,
                                std::uint32_t focus = 0)
        {
            gui::FrameCapture* capture = web.beginCapture(++frameNumber);
            const auto deadline = monotonicNs() + 3'000'000'000;
            while (capture == nullptr && waitForGate && monotonicNs() < deadline)
            {
                sleepForNs(2'000'000);
                capture = web.beginCapture(++frameNumber);
            }
            REQUIRE(capture != nullptr);
            readAt = monotonicNs();
            capture->prepare(kWidth, kHeight, gui::FrameCapture::Layout::Rgb565BottomUp);
            std::ranges::fill(capture->changed, std::uint8_t {0});
            auto* bytes = reinterpret_cast<unsigned char*>(capture->words.data());
            for (const int band : bands)
            {
                capture->changed[static_cast<std::size_t>(band)] = 1;
                for (int y = band * kTile; y < (band + 1) * kTile; ++y)
                    for (int x = 0; x < kWidth; ++x)
                    {
                        const auto v = static_cast<unsigned>((x * 7 + y * 13 + seed * 101) & 0xFFFF);
                        const auto at = static_cast<std::size_t>(x) * 2;
                        auto* to = bytes + static_cast<std::size_t>(kHeight - 1 - y) * kWidth * 2 + at;
                        auto* want = expected.data() + static_cast<std::size_t>(y) * kWidth * 2 + at;
                        to[0] = want[0] = static_cast<std::uint8_t>(v);
                        to[1] = want[1] = static_cast<std::uint8_t>(v >> 8);
                    }
            }
            web.finishCapture(frameNumber, focus);
        };
        // The viewer's next frame: whole, or tiles against its frame. Its image is then the screen's.
        const auto fetch = [&](bool whole, std::string_view focus = {})
        {
            const auto frame = request();
            CHECK(header(frame, "X-Drift-Text") == focus);
            CHECK(header(frame, "X-Drift-Format") == "rgb565");
            CHECK(header(frame, "X-Drift-Base") == (whole ? "0" : have));
            const auto body = frame.find("\r\n\r\n") + 4;
            std::vector<std::uint8_t> tiles(kMaskBytes + imageBytes(Wire::Rgb565));
            uLongf size = tiles.size();
            REQUIRE(uncompress(tiles.data(), &size, reinterpret_cast<const Bytef*>(frame.data() + body),
                               frame.size() - body) == Z_OK);
            REQUIRE(applyTiles(Wire::Rgb565, tiles.data(), size, viewer));
            CHECK(viewer == expected);
            have = header(frame, "X-Drift-Frame");
            return static_cast<int>((size - kMaskBytes) / (kTile * kTile * 2));
        };
        std::vector<int> every(kTilesY);
        for (int band = 0; band < kTilesY; ++band)
            every[static_cast<std::size_t>(band)] = band;
        refill(every, 0); // another format than the GUI's frame: whole
        CHECK(fetch(true) == kTiles);
        refill({}, 0, true, 9); // identical pixels, different field
        CHECK(fetch(false, "9") == 0);
        refill({}, 0);
        CHECK(fetch(false) == 0);
        refill({}, 0); // nothing drawn: nothing sent, the next frame is read
        refill({3}, 1);
        CHECK(fetch(false) == kTilesX);
        refill({5, 6}, 2);
        CHECK(fetch(false) == 2 * kTilesX);
        refill({3}, 0); // band 3 back as it was before its first change: the viewer still shows that change
        CHECK(fetch(false) == kTilesX);
        refill({0, 29}, 3);
        CHECK(fetch(false) == 2 * kTilesX);
        // The screen's pacing sets the rate: a frame drawn one 60 Hz tick after the last read is read at once, so a
        // late read (of a frame drawn while no request waited) never holds back the next drawn frame.
        refill({8}, 5);
        CHECK(fetch(false) == kTilesX);
        if (const auto tick = readAt + 16'700'000; monotonicNs() + 1'000'000 < tick)
        {
            sleepForNs(tick - monotonicNs());
            refill({9}, 5, false);
            CHECK(fetch(false) == kTilesX);
        }
        else
            WARN("the fetch took more than a tick: the read gap was not checked");
    }

    SECTION("only the text field shown to the connected browser accepts its keyboard edits")
    {
        auto& shell = host.shell();
        std::string have = "0";
        const auto nextFocus = [&]
        {
            const auto deadline = monotonicNs() + 3'000'000'000;
            std::string frame;
            do
            {
                web.capture(host);
                frame = browser.request("POST /frame", auth + "X-Drift-Frame: " + have + "\r\n");
            } while (frame.starts_with("HTTP/1.1 204") && monotonicNs() < deadline);
            REQUIRE(frame.starts_with("HTTP/1.1 200"));
            have = header(frame, "X-Drift-Frame");
            return header(frame, "X-Drift-Text");
        };
        const auto post = [&](const std::string& command, bool valid = true)
        {
            CAPTURE(command);
            const auto response = browser.request("POST /input", auth + "X-Drift-Input: " + command + "\r\n");
            REQUIRE(response.starts_with(valid ? "HTTP/1.1 204" : "HTTP/1.1 400"));
        };
        shell.state().reduceMotion = true; // no opening or closing fades between the frames under test
        CHECK(nextFocus().empty());
        REQUIRE(shell.open("browse.filterType"));
        REQUIRE(host.frame(surface, ms += 300));
        CHECK(nextFocus().empty()); // a regular list can interpret letters and Enter, but has no field
        REQUIRE(shell.typeText("T")); // Select TEXT by its initial, independent of the collection filters below it.
        REQUIRE(shell.textKey(gui::TextKey::Return)); // TEXT opens Search samples
        REQUIRE(host.frame(surface, ms += 300));
        const auto id = nextFocus();
        REQUIRE_FALSE(id.empty());
        const auto* dialog = dynamic_cast<const gui::Dialog*>(shell.topPopup());
        REQUIRE(dialog);
        const auto key = "key " + id + " ";
        const auto text = "text " + id + " ";
        for (const auto* bad : {"0", "xx", "00", "09", "0d0a", "c080", "c3", "eda080"})
            post(text + bad, false);
        post(text + std::string(512, '1'), false);
        post("key 0 Enter", false);
        post("key 1x Enter", false);
        post(key + "Play", false);
        CHECK(browser.request("POST /input", "X-Drift-Client: second\r\nX-Drift-Input: " + key + "Enter\r\n")
                  .starts_with("HTTP/1.1 409"));
        post(key + "Enter"); // empty query cannot be submitted
        web.pump(host);
        REQUIRE(shell.topPopup() == dialog);
        post(text + "636c6f7365"); // close
        post(text + "64");         // d
        web.pump(host);
        CHECK(dialog->field().text() == "closed");
        post(key + "Enter");
        post(key + "Enter"); // queued before the viewer was told that the dialog closed
        web.pump(host);
        CHECK_FALSE(shell.popupOpen());

        int button = -1;
        std::string result;
        gui::DialogRequest name;
        name.text = "Old";
        name.validate = [](std::string_view value) { return value.find('/') == value.npos ? "" : "Invalid name"; };
        name.onResult = [&](int chosen, std::string_view value)
        {
            button = chosen;
            result = value;
        };
        shell.showDialog(std::move(name));
        REQUIRE(host.frame(surface, ms += 300));
        const auto other = nextFocus();
        REQUIRE_FALSE(other.empty());
        REQUIRE(other != id);
        post(text + "78");
        post(key + "Enter"); // cannot confirm a different dialog
        web.pump(host);
        CHECK(button == -1);
        const auto edit = "key " + other + " ";
        const auto nameText = "text " + other + " ";
        post(nameText + "78");
        web.localTouch(host, {hal::TouchEvent::Kind::Down});
        web.pump(host);
        web.localTouch(host, {hal::TouchEvent::Kind::Up});
        const auto* rename = dynamic_cast<const gui::Dialog*>(shell.topPopup());
        REQUIRE(rename);
        CHECK(rename->field().text() == "Old"); // panel touch took priority
        post(nameText + "436166c3a92078"); // Café x, replacing the initial selection
        post(edit + "ArrowLeft");
        post(edit + "Delete");
        post(edit + "Backspace");
        post(nameText + "2f");
        post(edit + "Enter");
        web.pump(host);
        REQUIRE(shell.topPopup() == rename);
        CHECK_FALSE(rename->valid());
        post(edit + "Backspace");
        post(edit + "Escape");
        web.pump(host);
        CHECK(button == 0);
        CHECK(result == "Café");

        gui::ListRequest list;
        list.items = {{"One"}, {"Two"}};
        list.search = [&](std::string_view query, std::vector<int>& rows)
        {
            result = query;
            rows = {1};
        };
        list.onChoose = [&](int index, const gui::ListItem&) { button = index; };
        shell.showList(std::move(list));
        REQUIRE(host.frame(surface, ms += 300));
        const auto search = nextFocus();
        REQUIRE_FALSE(search.empty());
        const auto searchText = "text " + search + " ";
        const auto searchKey = "key " + search + " ";
        post(searchText + std::string(510, '6')); // a full field of 'f' in one request
        post(searchText + "61"); // no room left
        web.pump(host);
        CHECK(result == std::string(255, 'f'));
        post(searchKey + "SelectAll");
        post(searchText + "c3a978"); // éx
        post(searchKey + "ArrowLeft");
        post(searchKey + "ArrowLeft");
        post(searchKey + "Delete");
        web.pump(host);
        CHECK(result == "x");
        post(searchKey + "SelectAll");
        post(searchKey + "Delete");
        post(searchText + "54776f");
        post(searchKey + "Enter");
        web.pump(host);
        CHECK(result == "Two");
        CHECK(button == 1);
        CHECK_FALSE(shell.popupOpen());
        REQUIRE(host.frame(surface, ms += 300));
        CHECK(nextFocus().empty());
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
        CHECK(web.code() == "ON");
        CHECK(host.router().values().get("xy.touch", 0) == 0);
        CHECK(host.router().values().get("xy.hold", 0) == 0);
        char byte;
        CHECK(::recv(browser.fd, &byte, 1, 0) == 0);
        return;
    }
    CHECK(browser.request("POST /frame").starts_with("HTTP/1.1 403"));
    const std::string other = "X-Drift-Client: other\r\n";
    CHECK(browser.request("POST /frame", other).starts_with("HTTP/1.1 409"));
    CHECK(browser.request("POST /frame", other).starts_with("HTTP/1.1 409"));

    REQUIRE(host.router().command({"system.webDisplay"}));
    web.pump(host);
    CHECK(web.code() == "OFF");
    CHECK_FALSE(web.watching());
    CHECK(web.address().empty());
    char c;
    CHECK(::recv(browser.fd, &c, 1, 0) == 0);
}
