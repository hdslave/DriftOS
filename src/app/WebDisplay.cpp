#include "app/WebDisplay.h"

#include "app/GuiHost.h"
#include "app/WebDisplayPage.h"
#include "base/os/HttpServer.h"
#include "base/os/Time.h"
#include "base/os/WiredLease.h"
#include "base/rt/SpscQueue.h"
#include "base/threads/Spawn.h"
#include "gui/core/Touch.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <mutex>
#include <optional>
#include <zlib.h>

namespace app
{
namespace
{
using base::os::HttpServer;
using base::os::Ipv4;
using base::os::monotonicNs;
using Event = hal::ControlEvent;
using Kind = Event::Kind;
using gui::touch::kDown;
using gui::touch::kDrag;
using gui::touch::kUp;

constexpr int kWidth = 800, kHeight = 480;
constexpr std::int64_t kSecond = 1'000'000'000;

Ipv4 addressOf(const std::string& name)
{
    if (name.empty())
        return Ipv4::loopback();
    Ipv4 primary, alias;
    for (const auto& nic : base::os::networkInterfaces())
        if (nic.up)
        {
            if (nic.name == name)
                primary = nic.address;
            if (name == "eth0" && nic.name == "eth0:driftnet")
                alias = nic.address;
        }
    // Follow an existing temporary lease without starting or changing network audio.
    if (alias != Ipv4::any() && (primary == Ipv4::any() || (primary.octets[0] == 169 && primary.octets[1] == 254)))
        return alias;
    return primary;
}

std::string reply(std::string_view status, std::string_view body = {}, std::string_view extra = {})
{
    std::string out = "HTTP/1.1 ";
    out += status;
    out += "\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n";
    out += extra;
    if (! status.starts_with("204"))
        out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += "\r\n";
    out += body;
    return out;
}

bool number(std::string_view text, std::int16_t& value)
{
    if (text.empty())
        return false;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ptr == end && parsed.ec == std::errc{};
}

std::optional<Event> parseInput(std::string_view input, std::int64_t now)
{
    Event event{Kind::Touch, hal::Control::Screen, 0, hal::kSourceVirtual, now};
    if (input == "click")
        return Event{Kind::Press, hal::Control::SelectorPush, 127, hal::kSourceVirtual, now};
    if (input.starts_with("turn "))
    {
        if (! number(input.substr(5), event.value) || event.value == 0 || event.value < -8 || event.value > 8)
            return {};
        event.kind = Kind::Turn;
        event.control = hal::Control::Selector;
        return event;
    }
    if (input == "hold")
        return Event{Kind::Touch, hal::Control::Screen, -1, hal::kSourceVirtual, now};
    const auto space = input.find(' ');
    if (space == input.npos)
        return {};
    const auto action = input.substr(0, space);
    if (action != "down" && action != "move" && action != "up")
        return {};
    event.value = action == "down" ? kDown : action == "move" ? kDrag : kUp;
    input.remove_prefix(space + 1);
    const auto split = input.find(' ');
    if (split == input.npos || ! number(input.substr(0, split), event.x) ||
        ! number(input.substr(split + 1), event.y) || event.x < 0 || event.x >= kWidth || event.y < 0 ||
        event.y >= kHeight)
        return {};
    return event;
}
} // namespace

struct WebDisplay::Session
{
    ~Session()
    {
        quit.store(true);
        if (worker.joinable())
            worker.join();
        if (encoder.state)
            deflateEnd(&encoder);
    }

    base::os::Thread worker;
    std::atomic<bool> quit{false};
    std::mutex mutex; // status string only
    std::string url = "WAITING FOR ETHERNET";
    std::string pin;
    base::rt::SpscQueue<Event, 64> incoming;

    // The worker requests one frame. The UI hands the buffer over only when complete.
    // If the browser stalls, neither a queue of frames nor repeated GPU reads accumulate.
    enum class State
    {
        Idle,
        Refresh,
        Requested,
        Ready
    };
    std::atomic<State> state{State::Idle};
    std::vector<std::uint32_t> pixels;
    hal::Size size;
    std::uint64_t captured = 0;
    std::int64_t nextRead = 0;

    // Worker only. Clients acknowledge the last received frame so an idle UI costs no pixel traffic.
    std::vector<unsigned char> rgba;
    std::string compressed, revision, owner;
    z_stream encoder{};
    std::int64_t ownerUntil = 0, retryAt = 0;

    bool encode()
    {
        // Software gives us the canvas. GLES may include a centred letterbox on desktop.
        const int w = size.width, h = size.height;
        const int cw = std::min(w, h * kWidth / kHeight);
        const int ch = std::min(h, w * kHeight / kWidth);
        if (cw < 1 || ch < 1)
            return false;
        // At panel size we own the pixel buffer until Idle. Convert each pixel in place
        // so the unit needs neither a second full canvas nor a horizontal resample.
        constexpr std::size_t bytes = kWidth * kHeight * 4;
        const bool native = w == kWidth && h == kHeight;
        if (! native)
            rgba.resize(bytes);
        auto* const input = native ? reinterpret_cast<unsigned char*>(pixels.data()) : rgba.data();
        auto* dest = input;
        const auto write = [&dest](std::uint32_t pixel) {
            *dest++ = static_cast<unsigned char>(pixel >> 16);
            *dest++ = static_cast<unsigned char>(pixel >> 8);
            *dest++ = static_cast<unsigned char>(pixel);
            *dest++ = 255;
        };
        if (native)
        {
            for (int i = 0; i < kWidth * kHeight; ++i)
                write(pixels[i]);
        }
        else
        {
            for (int y = 0; y < kHeight; ++y)
            {
                const auto* row = pixels.data() + ((h - ch) / 2 + y * ch / kHeight) * w + (w - cw) / 2;
                for (int x = 0; x < kWidth; ++x)
                    write(row[x * cw / kWidth]);
            }
        }
        // Allocate the compressor only for a paired viewer. Reset its dictionary
        // between HTTP replies so every frame decodes independently.
        if (! encoder.state)
        {
            if (deflateInit(&encoder, Z_BEST_SPEED) != Z_OK)
                return false;
            compressed.resize(deflateBound(&encoder, bytes));
        }
        else if (deflateReset(&encoder) != Z_OK)
            return false;
        encoder.next_in = input;
        encoder.avail_in = static_cast<uInt>(bytes);
        encoder.next_out = reinterpret_cast<Bytef*>(compressed.data());
        encoder.avail_out = static_cast<uInt>(compressed.size());
        if (deflate(&encoder, Z_FINISH) != Z_STREAM_END)
            return false;
        revision = std::to_string(captured);
        return true;
    }

    std::string handle(const HttpServer::Request& request)
    {
        if (request.method == "GET" && request.path == "/")
            return reply("200 OK", kWebDisplayPage,
                         "Content-Type: text/html; charset=utf-8\r\n"
                         "Content-Security-Policy: default-src 'none'; connect-src 'self'; style-src 'unsafe-inline'; "
                         "script-src 'unsafe-inline'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n");
        if (request.method != "POST" || (request.path != "/frame" && request.path != "/input"))
            return reply("404 Not Found");

        const auto now = monotonicNs();
        const auto client = request.header("X-Drift-Client");
        // Custom headers, no cookies or CORS. One active tab, with a short lease on disconnect.
        if (client.empty() || client.size() > 48 || request.header("X-Drift-Code").empty())
            return reply("403 Forbidden");
        if (now < retryAt && (client != owner || now >= ownerUntil))
            return reply("429 Too Many Requests");
        if (request.header("X-Drift-Code") != pin)
        {
            retryAt = now + kSecond;
            return reply("403 Forbidden");
        }
        if (client != owner && now < ownerUntil)
            return reply("409 Conflict");
        if (request.path == "/input")
        {
            if (client != owner || now >= ownerUntil)
                return reply("409 Conflict");
            const auto input = parseInput(request.header("X-Drift-Input"), now);
            if (! input)
                return reply("400 Bad Request");
            if (! incoming.push(*input))
                return reply("503 Service Unavailable");
            return reply("204 No Content");
        }

        if (now >= ownerUntil)
        {
            // A new viewer must see the current display, including a screen saver that
            // started while no one was connected. Never return the previous tab's image.
            owner = client;
            revision.clear();
            state.store(State::Refresh);
        }
        else if (state.load() == State::Idle)
            state.store(State::Requested);
        ownerUntil = now + 2 * kSecond;
        if (revision.empty() || request.header("X-Drift-Frame") == revision)
            return reply("204 No Content");
        return reply("200 OK", std::string_view(compressed.data(), encoder.total_out),
                     "Content-Type: application/octet-stream\r\nContent-Encoding: deflate\r\n"
                     "X-Drift-Frame: " +
                         revision + "\r\n");
    }

    void run(const std::string& interface, std::uint16_t port)
    {
        HttpServer server;
        Ipv4 bound;
        std::int64_t checkAt = 0;
        const HttpServer::Handler respond = [this](const auto& request) { return handle(request); };
        while (! quit.load())
        {
            const auto now = monotonicNs();
            if (now >= checkAt)
            {
                checkAt = now + kSecond;
                const auto address = addressOf(interface);
                if (address != bound)
                {
                    server.close();
                    bound = {};
                    std::string status = "WAITING FOR ETHERNET";
                    if (address != Ipv4::any())
                    {
                        if (server.listen(address, port))
                        {
                            bound = address;
                            status = "http://" + bound.text() + ":" + std::to_string(server.port());
                        }
                        else
                            status = "PORT UNAVAILABLE";
                    }
                    const std::lock_guard lock(mutex);
                    url = std::move(status);
                }
            }
            if (state.load() == State::Ready)
            {
                if (encode())
                    state.store(State::Idle);
                else
                {
                    revision.clear();
                    state.store(State::Refresh);
                }
            }
            if (now >= ownerUntil)
            {
                auto expected = state.load();
                if (expected == State::Requested || expected == State::Refresh)
                    state.compare_exchange_strong(expected, State::Idle);
            }
            server.poll(respond, now < ownerUntil ? 8 : 40);
        }
    }
};

WebDisplay::WebDisplay(const base::threads::ThreadMap& map, std::string interface, std::uint16_t port)
    : map_(map), interface_(std::move(interface)), port_(port)
{
    // Keep compression and TCP off the codec, DSP and RTP cores when the worker
    // mask allows it. Only this session's worker changes (on the unit, 0+2 -> 0).
    using base::threads::Role;
    const auto audio = map[Role::Audio].cores | map[Role::Dsp].cores | map[Role::DriftNet].cores;
    if (const auto available = map[Role::Worker].cores & ~audio)
        map_[Role::Worker].cores = available;
}

WebDisplay::~WebDisplay() = default;

std::string WebDisplay::code() const
{
    if (! enabled_)
        return "OFF";
    if (stopPending_ || ! session_)
        return "STARTING";
    return session_->worker.joinable() ? "ON     CODE " + session_->pin : "START FAILED";
}

std::string WebDisplay::address() const
{
    if (! enabled_ || stopPending_ || ! session_ || ! session_->worker.joinable())
        return {};
    const std::lock_guard lock(session_->mutex);
    return session_->url;
}

void WebDisplay::lift(GuiHost& gui)
{
    if (! touching_)
        return;
    touching_ = false;
    last_.value = kUp;
    last_.timeNs = monotonicNs();
    gui.control(last_, static_cast<double>(last_.timeNs) / 1e6);
}

void WebDisplay::localTouch(GuiHost& gui, const hal::TouchEvent& event)
{
    local_ = event.kind != hal::TouchEvent::Kind::Up;
    if (local_)
        lift(gui);
    else if (session_)
        localRelease_ = monotonicNs(); // A whole panel gesture can arrive between two pumps.
}

void WebDisplay::pump(GuiHost& gui)
{
    if (stopPending_)
    {
        lift(gui);
        session_.reset();
        stopPending_ = false;
    }
    if (! enabled_)
        return;
    if (! session_)
    {
        session_ = std::make_unique<Session>();
        std::uint64_t random = 0;
        if (! base::os::randomCookie(random))
            return;
        session_->pin = std::to_string(10'000'000 + random % 90'000'000);
        auto worker = base::threads::spawn(
            map_, base::threads::Role::Worker,
            [s = session_.get(), nic = interface_, port = port_] { s->run(nic, port); }, "web-display");
        if (worker)
            session_->worker = std::move(worker.value());
    }
    const auto now = monotonicNs();
    if (touching_ && now >= liftAt_)
        lift(gui);
    Event e;
    for (unsigned i = 0; enabled_ && ! stopPending_ && i < 32 && session_->incoming.pop(e); ++i)
    {
        if (local_ || e.timeNs <= localRelease_ || now - e.timeNs > kSecond)
            continue;
        const double ms = static_cast<double>(e.timeNs) / 1e6;
        if (e.kind == Kind::Touch)
        {
            if (e.value == kDown)
                lift(gui);
            else if (! touching_)
                continue;
            liftAt_ = e.timeNs + kSecond;
            if (e.value == -1) // heartbeat keeps a stationary touch down
                continue;
            touching_ = e.value != kUp;
            last_ = e;
        }
        gui.control(e, ms);
        if (e.kind == Kind::Press)
        {
            e.kind = Kind::Release;
            e.value = 0;
            gui.control(e, ms);
        }
    }
}

std::vector<std::uint32_t>* WebDisplay::beginCapture(std::uint64_t frame)
{
    if (! enabled_ || stopPending_ || ! session_)
        return nullptr;
    auto& s = *session_;
    const auto state = s.state.load();
    if (state != Session::State::Refresh && (state != Session::State::Requested || frame == s.captured))
        return nullptr;
    const auto now = monotonicNs();
    if (now < s.nextRead)
        return nullptr;
    s.nextRead = now + kSecond / 15;
    return &s.pixels;
}

void WebDisplay::finishCapture(std::uint64_t frame, hal::Size size)
{
    session_->size = size;
    session_->captured = frame;
    session_->state.store(Session::State::Ready);
}

void WebDisplay::capture(const GuiHost& gui)
{
    hal::Size size;
    if (auto* pixels = beginCapture(gui.framesDrawn()); pixels && gui.readFrame(*pixels, size))
        finishCapture(gui.framesDrawn(), size);
}
} // namespace app
