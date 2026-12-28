#include "app/WebDisplay.h"

#include "app/GuiHost.h"
#include "app/WebDisplayFrame.h"
#include "app/WebDisplayPage.h"
#include "base/Log.h"
#include "base/Names.h"
#include "base/os/Event.h"
#include "base/os/HttpServer.h"
#include "base/os/Time.h"
#include "base/rt/SpscQueue.h"
#include "base/threads/Spawn.h"
#include "gui/core/Touch.h"
#include "gui/widgets/TextField.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <mutex>
#include <optional>
#include <utility>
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

using web::kHeight;
using web::kWidth;
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kLease = 2 * kSecond; // a viewer that stops asking for frames lets go after this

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

bool number(std::string_view text, auto& value)
{
    if (text.empty())
        return false;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ptr == end && parsed.ec == std::errc{};
}

std::optional<Event> parseControl(std::string_view input, std::int64_t now)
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

// One ordered queue for pointer and keyboard input. A paste or composed word is a single edit.
struct Input
{
    Event event{};
    std::uint32_t focus = 0;
    gui::TextKey key{};
    std::array<char, gui::TextField::kMaxBytes> text{};
};

std::optional<Input> parseInput(std::string_view input, std::int64_t now)
{
    Input result;
    const bool text = input.starts_with("text ");
    if (! text && ! input.starts_with("key "))
    {
        const auto event = parseControl(input, now);
        if (! event)
            return {};
        result.event = *event;
        return result;
    }

    result.event.timeNs = now;
    input.remove_prefix(text ? 5 : 4);
    const auto split = input.find(' ');
    if (split == input.npos || ! number(input.substr(0, split), result.focus) || ! result.focus)
        return {};
    input.remove_prefix(split + 1);
    if (! text)
    {
        using Key = gui::TextKey;
        static constexpr std::pair<std::string_view, Key> keys[] = {
            {"Backspace", Key::Backspace}, {"Delete", Key::Delete}, {"SelectAll", Key::SelectAll},
            {"ArrowLeft", Key::Left}, {"ArrowRight", Key::Right}, {"WordLeft", Key::WordLeft},
            {"WordRight", Key::WordRight}, {"Home", Key::Home}, {"End", Key::End},
            {"ArrowUp", Key::Up}, {"ArrowDown", Key::Down}, {"PageUp", Key::PageUp},
            {"PageDown", Key::PageDown}, {"Enter", Key::Return}, {"Escape", Key::Escape}};
        for (const auto& [name, key] : keys)
            if (input == name)
            {
                result.key = key;
                return result;
            }
        return {};
    }

    // Hex keeps spaces and UTF-8 intact in the HTTP header. Only single-line text fits the field.
    if (input.empty() || input.size() % 2 || input.size() / 2 >= result.text.size())
        return {};
    for (std::size_t i = 0; i < input.size(); i += 2)
    {
        unsigned char byte = 0;
        const auto* p = input.data() + i;
        const auto parsed = std::from_chars(p, p + 2, byte, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != p + 2 || byte < 0x20 || byte == 0x7f)
            return {};
        result.text[i / 2] = static_cast<char>(byte);
    }
    if (! base::isValidUtf8(result.text.data()))
        return {};
    return result;
}
} // namespace

bool web::ownHost(std::string_view host) noexcept
{
    const auto number = [&](unsigned most)
    {
        unsigned v = 0;
        const auto end = std::from_chars(host.data(), host.data() + host.size(), v);
        host.remove_prefix(static_cast<std::size_t>(end.ptr - host.data()));
        return end.ec == std::errc{} && v <= most;
    };
    const auto skip = [&](std::string_view text)
    {
        const bool found = host.starts_with(text);
        if (found)
            host.remove_prefix(text.size());
        return found;
    };
    if (! skip("localhost") &&
        ! (number(255) && skip(".") && number(255) && skip(".") && number(255) && skip(".") && number(255)))
        return false;
    return host.empty() || (skip(":") && number(65535) && host.empty());
}

void web::CaptureCadence::observe(std::int64_t now, float load, std::uint64_t xruns, std::uint32_t dropped) noexcept
{
    // Use the plug-in redraw threshold. Counts sampled before a viewer connects or a long pause are just a baseline.
    constexpr float highLoad = 0.8f;
    const bool recent = lastSample_ >= 0 && now - lastSample_ < kLease;
    const bool lost = recent && (xruns > xruns_ || dropped > dropped_);
    if (lost)
    {
        // A second loss during recovery means the first reduction did not give audio enough room.
        if (lastDrop_ >= 0 && now - lastDrop_ < kSecond)
            protectUntil_ = now + kSecond;
        lastDrop_ = now;
    }
    if (load >= highLoad || lost)
        slowUntil_ = now + kSecond;
    lastSample_ = now;
    xruns_ = xruns;
    dropped_ = dropped;
}

bool web::CaptureCadence::acquire(std::int64_t now) noexcept
{
    // Normally the screen paces the viewer. Allow a late capture and the next draw one 60 Hz tick apart.
    // Under audio pressure read roughly every third 30 Hz frame, with room for tick jitter. No catch-up queue.
    constexpr std::int64_t normalGap = 12'000'000, loadedGap = 90'000'000;
    const auto gap = now < protectUntil_ ? kSecond / 2 : now < slowUntil_ ? loadedGap : normalGap;
    if (lastRead_ >= 0 && now - lastRead_ < gap)
        return false;
    lastRead_ = now;
    return true;
}

struct WebDisplay::Session
{
    ~Session()
    {
        quit.store(true);
        wake.signal();
        if (worker.joinable())
            worker.join();
        if (encoder.state)
            deflateEnd(&encoder);
        if (stats.frames > 0)
        {
            const auto sentFrames = static_cast<double>(stats.frames);
            APP_LOG_INFO("web", "display: %llu frames sent (%llu whole), %.0f tiles and %.1f KiB a frame, encode mean "
                                "%.2f ms max %.2f ms, %llu captures unchanged",
                         static_cast<unsigned long long>(stats.frames), static_cast<unsigned long long>(stats.whole),
                         static_cast<double>(stats.tiles) / sentFrames, static_cast<double>(stats.bytes) / sentFrames / 1024.0,
                         static_cast<double>(stats.encodeNs) / sentFrames / 1e6,
                         static_cast<double>(stats.encodeMaxNs) / 1e6,
                         static_cast<unsigned long long>(stats.unchanged));
        }
    }

    base::os::Thread worker;
    std::atomic<bool> quit{false};
    base::os::Event wake; // a finished capture ends the worker's wait at once
    std::mutex mutex; // status string only
    std::string url = "WAITING FOR ETHERNET";
    std::int64_t holdNs = kSecond;
    std::atomic<std::int64_t> watchedUntil{0}; // the active viewer's lease, for the UI thread (WebDisplay::watching)
    base::rt::SpscQueue<Input, 64> incoming;

    // The worker requests one frame. The UI hands the capture over only when complete, in the renderer's own layout,
    // and the worker converts it. One frame is captured per frame sent: if the browser stalls, neither a queue of
    // frames nor repeated GPU reads accumulate.
    enum class State
    {
        Idle,
        Refresh,
        Requested,
        Ready
    };
    std::atomic<State> state{State::Idle};
    gui::FrameCapture capture;
    std::uint64_t captured = 0;
    std::uint32_t capturedFocus = 0;
    web::CaptureCadence cadence;

    // Only the worker touches the encoder. It holds either the last sent image or the one reply pending
    // against it. While pending no capture is requested, so a stale viewer can always get the newest image.
    web::FrameEncoder frames;
    std::uint64_t revision = 0, tilesBase = 0;
    std::uint32_t textFocus = 0;
    bool pending = false;
    std::string compressed, owner;
    std::size_t compressedSize = 0;
    z_stream encoder{};
    std::int64_t ownerUntil = 0;
    struct
    {
        std::uint64_t frames = 0, whole = 0, tiles = 0, bytes = 0, unchanged = 0;
        std::int64_t encodeNs = 0, encodeMaxNs = 0;
    } stats;

    bool compress(std::int64_t start)
    {
        // Allocate the compressor only for an active viewer. Reset its dictionary
        // between HTTP replies so every frame decodes independently.
        if (! encoder.state)
        {
            if (deflateInit(&encoder, Z_BEST_SPEED) != Z_OK)
                return false;
        }
        else if (deflateReset(&encoder) != Z_OK)
            return false;
        const auto tiles = frames.tiles();
        const auto bound = deflateBound(&encoder, static_cast<uLong>(tiles.size()));
        if (compressed.size() < bound)
            compressed.resize(bound);
        encoder.next_in = tiles.data();
        encoder.avail_in = static_cast<uInt>(tiles.size());
        encoder.next_out = reinterpret_cast<Bytef*>(compressed.data());
        encoder.avail_out = static_cast<uInt>(compressed.size());
        if (deflate(&encoder, Z_FINISH) != Z_STREAM_END)
            return false;
        compressedSize = encoder.total_out;
        const auto spent = monotonicNs() - start;
        stats.encodeNs += spent;
        stats.encodeMaxNs = std::max(stats.encodeMaxNs, spent);
        return true;
    }

    // The capture becomes the next frame, unless it shows nothing the viewer has not been sent.
    void ingest()
    {
        const auto start = monotonicNs();
        const auto previous = frames.wire();
        const int count = frames.update(capture, revision != 0);
        // A replacement dialog can look identical. Send the new focus even with an empty tile mask.
        if (count == 0 && capturedFocus == textFocus)
        {
            ++stats.unchanged;
            state.store(State::Requested);
            return;
        }
        pending = count >= 0 && compress(start);
        textFocus = capturedFocus;
        tilesBase = previous == frames.wire() ? revision : 0;
        // On failure the encoder might have advanced. The next capture must be sent whole.
        revision = pending ? captured : 0;
        state.store(pending ? State::Idle : State::Refresh);
    }

    void requestNext()
    {
        auto expected = State::Idle;
        state.compare_exchange_strong(expected, State::Requested);
    }

    std::string frameReply()
    {
        const auto format = frames.wire();
        ++stats.frames;
        stats.whole += tilesBase == 0 ? 1 : 0;
        const auto tileBytes = static_cast<std::size_t>(web::kTile * web::kTile * web::bytesPerPixel(format));
        stats.tiles += (frames.tiles().size() - web::kMaskBytes) / tileBytes;
        stats.bytes += compressedSize;
        return reply("200 OK", std::string_view(compressed.data(), compressedSize),
                     "Content-Type: application/octet-stream\r\nContent-Encoding: deflate\r\nX-Drift-Frame: " +
                         std::to_string(revision) + "\r\nX-Drift-Base: " + std::to_string(tilesBase) +
                         (textFocus ? "\r\nX-Drift-Text: " + std::to_string(textFocus) : "") +
                         "\r\nX-Drift-Format: " + (format == web::Wire::Rgb565 ? "rgb565" : "rgba") + "\r\n");
    }

    std::optional<std::string> handle(const HttpServer::Request& request)
    {
        if (! web::ownHost(request.header("Host")))
            return reply("421 Misdirected Request", "Open the BROWSER ADDRESS shown on the sampler.",
                         "Content-Type: text/plain; charset=utf-8\r\n");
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
        // Older pages still send X-Drift-Code; it is ignored now that pairing is automatic.
        if (client.empty() || client.size() > 48)
            return reply("403 Forbidden");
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
            revision = 0;
            pending = false;
            state.store(State::Refresh);
        }
        ownerUntil = now + kLease; // a held request renews it on every poll
        watchedUntil.store(ownerUntil, std::memory_order_relaxed);
        std::uint64_t has = 0; // the frame the viewer has (0: none)
        if (const auto text = request.header("X-Drift-Frame");
            std::from_chars(text.data(), text.data() + text.size(), has).ec != std::errc{})
            has = 0;
        if (revision != 0 && (pending ? tilesBase != 0 && has != tilesBase : has != revision))
        {
            // The viewer lost an earlier reply. Rebuild a whole frame from the worker's latest image.
            frames.whole();
            tilesBase = 0;
            if (! compress(now))
            {
                pending = false;
                revision = 0;
                state.store(State::Refresh);
                return reply("503 Service Unavailable");
            }
            pending = true;
        }
        if (pending)
        {
            pending = false;
            requestNext(); // the UI can read the next frame while this one travels
            return frameReply();
        }
        requestNext();
        // The viewer is up to date. Answer when the next frame is ready, or with 204 if the screen stays still.
        if (now - request.since < holdNs)
            return std::nullopt;
        return reply("204 No Content");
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
                ingest();
            if (now >= ownerUntil)
            {
                auto expected = state.load();
                if (expected == State::Requested || expected == State::Refresh)
                    state.compare_exchange_strong(expected, State::Idle);
            }
            // A finished capture wakes the worker; the timeout only ends a held request and paces the checks.
            const bool live = now < ownerUntil;
            server.poll(respond, live ? (wake.valid() ? 50 : 8) : 40, &wake);
        }
    }
};

WebDisplay::WebDisplay(const base::threads::ThreadMap& map, std::string interface, std::uint16_t port,
                       std::int64_t holdNs)
    : map_(map), interface_(std::move(interface)), port_(port), holdNs_(holdNs)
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
    return session_->worker.joinable() ? "ON" : "START FAILED";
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
        session_->holdNs = holdNs_;
        auto worker = base::threads::spawn(
            map_, base::threads::Role::Worker,
            [s = session_.get(), nic = interface_, port = port_] { s->run(nic, port); }, "web-display");
        if (worker)
            session_->worker = std::move(worker.value());
    }
    const auto now = monotonicNs();
    if (touching_ && now >= liftAt_)
        lift(gui);
    Input input;
    for (unsigned i = 0; enabled_ && ! stopPending_ && i < 32 && session_->incoming.pop(input); ++i)
    {
        auto& e = input.event;
        if (local_ || e.timeNs <= localRelease_ || now - e.timeNs > kSecond)
            continue;
        const double ms = static_cast<double>(e.timeNs) / 1e6;
        if (input.focus)
        {
            gui.textInput(input.focus, input.text.data(), input.key, ms);
            continue;
        }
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

gui::FrameCapture* WebDisplay::beginCapture(std::uint64_t frame)
{
    if (! enabled_ || stopPending_ || ! session_)
        return nullptr;
    auto& s = *session_;
    const auto state = s.state.load();
    if (state != Session::State::Refresh && (state != Session::State::Requested || frame == s.captured))
        return nullptr;
    return s.cadence.acquire(monotonicNs()) ? &s.capture : nullptr;
}

bool WebDisplay::watching() const
{
    return enabled_ && ! stopPending_ && session_ &&
           monotonicNs() < session_->watchedUntil.load(std::memory_order_relaxed);
}

void WebDisplay::observeAudio(float load, std::uint64_t xruns, std::uint32_t dropped)
{
    if (session_)
        session_->cadence.observe(monotonicNs(), load, xruns, dropped);
}

void WebDisplay::finishCapture(std::uint64_t frame, std::uint32_t textFocus)
{
    session_->captured = frame;
    session_->capturedFocus = textFocus;
    session_->state.store(Session::State::Ready);
    session_->wake.signal();
}

void WebDisplay::capture(const GuiHost& gui)
{
    if (auto* frame = beginCapture(gui.framesDrawn()); frame && gui.captureFrame(*frame))
        finishCapture(gui.framesDrawn(), gui.drawnTextFocus());
}
} // namespace app
