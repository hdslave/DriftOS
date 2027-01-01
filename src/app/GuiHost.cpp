#include "app/GuiHost.h"
#include "params/Params.h"

#include "app/DeckHost.h"
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/MidiHost.h"
#include "app/MidiMap.h"
#include "app/PowerHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"
#include "app/WebDisplay.h"
#include "gui/popups/InputSourcesView.h"
#include "app/views/Areas.h"
#include "base/Log.h"
#include "base/os/Time.h"
#include "edit/CommandBus.h"
#include "gui/core/Touch.h"
#include "gui/film/Player.h"
#include "gui/render/GlesRenderer.h"
#include "gui/screens/Screens.h"
#include "hal/Platform.h"
#include "model/MuteLayers.h"
#include "model/RibbonLaw.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace app
{
// The renderer's pixels: an offscreen canvas-sized buffer (persistent, so damage tracking holds), copied centred into
// the surface's back buffer at present.
class GuiHost::Presenter final : public gui::PixelPresenter
{
public:
    Presenter(int w, int h) : w_(w), h_(h), px_(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0u) {}
    int width() const noexcept override { return w_; }
    int height() const noexcept override { return h_; }
    std::uint32_t* pixels() noexcept override { return px_.data(); }
    int stridePixels() const noexcept override { return w_; }
    bool present() override { return blit(); }
    bool presentRects(std::span<const gui::IRect> rects) override
    {
        if (surface_ == nullptr || ! surface_->keepsBackBuffer())
            return blit();
        auto* fb = surface_->backBuffer();
        if (fb == nullptr || fb->pixels == nullptr || fb->format != hal::PixelFormat::Xrgb8888 ||
            fb->size != hal::Size{w_, h_})
            return blit(); // a full copy fills the letterbox as well
        std::array<hal::Rect, gui::DamageTracker::kMaxRects> damage{};
        std::size_t count = 0;
        for (const auto& r : rects)
        {
            for (int y = r.y0; y < r.y1; ++y)
            {
                auto* row = static_cast<std::uint8_t*>(fb->pixels) + static_cast<std::ptrdiff_t>(y) * fb->strideBytes;
                std::memcpy(row + r.x0 * sizeof(std::uint32_t), px_.data() + static_cast<std::size_t>(y) * w_ + r.x0,
                            static_cast<std::size_t>(r.x1 - r.x0) * sizeof(std::uint32_t));
            }
            damage[count++] = {r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0};
        }
        surface_->present({damage.data(), count});
        return true;
    }
    std::string describe() const override { return "offscreen canvas → surface"; }
    void setSurface(hal::RenderSurface* s) noexcept { surface_ = s; }
    const std::vector<std::uint32_t>& canvas() const noexcept { return px_; }

private:
    bool blit()
    {
        if (surface_ == nullptr)
            return false;
        auto* fb = surface_->backBuffer();
        if (fb == nullptr || fb->pixels == nullptr || fb->format != hal::PixelFormat::Xrgb8888)
            return false;
        const int W = fb->size.width, H = fb->size.height;
        const int ox = (W - w_) / 2, oy = (H - h_) / 2;
        const std::uint32_t bg = px_.empty() ? 0u : px_[0]; // the canvas background fills the letterbox
        for (int y = 0; y < H; ++y)
        {
            auto* row = static_cast<std::uint32_t*>(
                static_cast<void*>(static_cast<std::uint8_t*>(fb->pixels) + static_cast<std::ptrdiff_t>(y) * fb->strideBytes));
            const int sy = y - oy;
            if (sy < 0 || sy >= h_)
            {
                std::fill(row, row + W, bg);
                continue;
            }
            const int x0 = std::max(0, ox), x1 = std::min(W, ox + w_);
            std::fill(row, row + x0, bg);
            if (x1 > x0)
                std::memcpy(row + x0, px_.data() + static_cast<std::size_t>(sy) * static_cast<std::size_t>(w_) + (x0 - ox),
                            sizeof(std::uint32_t) * static_cast<std::size_t>(x1 - x0));
            std::fill(row + std::max(x1, x0), row + W, bg);
        }
        surface_->present({});
        return true;
    }
    int w_, h_;
    std::vector<std::uint32_t> px_;
    hal::RenderSurface* surface_ = nullptr;
};

GuiHost::GuiHost(edit::CommandBus& bus, EngineHost* engine, std::string atlasDir, std::filesystem::path settingsFile,
                 AppContext context)
    : bus_(bus), engine_(engine), atlasDir_(std::move(atlasDir)), settings_(std::move(settingsFile)),
      context_(context), values_(bus, &pattern_)
{
    context_.bus = &bus;
    context_.engine = engine;
    bus.history().setAppLimits();
    if (const auto* display = context_.platform != nullptr ? context_.platform->display() : nullptr)
    {
        refreshHz_ = display->mode().refreshHz;
        textScrollCadence_ = gui::TextScrollCadence(refreshHz_);
        if (refreshHz_ > 0)
            watchedGapMs_ = 1000.0 / kWatchedHz - 500.0 / refreshHz_;
    }
    if (context_.settings == nullptr) // the application's (shared with its subsystems), else the GUI's own
        context_.settings = &settings_;
    context_.settings->attachProject(&bus);
    values_.setFallback(&router_.values()); // the areas' keys (UiRouter::addValues), then the UTILITY settings
    router_.setValuesFallback(context_.settings);
    gui::screens::registerAll(screens_, bodies_);
    gui::screens::registerPopups(popups_);
    gui::ShellConfig cfg;
    cfg.popups = &popups_;
    cfg.screens = &screens_;
    cfg.bodies = &bodies_;
    cfg.values = &values_;
    cfg.measure = [this](gui::TextStyleId s, std::string_view t) {
        // Canvas lpx: the atlas measures surface pixels at its scale. Before the atlas exists: a rough width.
        return atlas_.loaded() ? atlas_.measure(s, t) / atlas_.scale() : 9.0f * static_cast<float>(t.size());
    };
    cfg.log = [](const std::string& line) { APP_LOG_DEBUG("gui", "%s", line.c_str()); };
    cfg.commands = [this](const gui::UiCommand& c) {
        if (router_.command(c))
            return true;
        if (! router_.hasCommand(c.id))
            APP_LOG_INFO("gui", "command %.*s (%d, %d, %d): not implemented yet", static_cast<int>(c.id.size()),
                         c.id.data(), c.a, c.b, c.c);
        return false;
    };
    cfg.views = [this](std::string_view name) { return router_.view(name); };
    shell_ = std::make_unique<gui::Shell>(std::move(cfg));
    context_.host = shell_.get();
    if (context_.plugins != nullptr)
        values_.setTrackTypeGuard([this](int scene, int track) {
            const auto& current =
                bus_.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
            if (current.plugin.id.empty())
                return true;
            const auto allowed = context_.plugins->checkSelection(scene, false);
            if (! allowed)
                shell_->showToast(allowed.error().message);
            return static_cast<bool>(allowed);
        });
    // Both panel shortcuts and UTILITY go through the same checked return to the launcher.
    if (context_.exitToBootmenu)
        context_.exitToBootmenu = [this, leave = context_.exitToBootmenu] {
            if (! allowBootmenuExit())
                return;
            if (! bus_.dirty())
            {
                leave();
                return;
            }
            gui::MessageRequest message;
            message.title = "QUIT TO BOOT MENU";
            message.lines = {"The project has unsaved changes.", "Return to the boot menu?",
                             "DriftOS will keep a recovery copy."};
            message.buttons = {{"CANCEL", gui::ButtonStyle::Plain}, {"OK", gui::ButtonStyle::Primary}};
            message.defaultButton = 0;
            message.onResult = [this, leave](int button) {
                if (button == 1 && allowBootmenuExit())
                    leave();
            };
            shell_->showMessage(std::move(message));
        };
    surface_ = std::make_unique<SurfaceHost>(*shell_, bus, engine, context_.settings, context_.platform,
                                             context_.document, context_.samples, context_.plugins, context_.decks);
    context_.performer = &surface_->performer();
    context_.performer->setStripTaker(context_.decks);
    context_.stripMode = [this](int mode)
    {
        auto& performer = surface_->performer();
        performer.setStripMode(mode);
        auto& ui = shell_->state();
        ui.stripMode = performer.stripMode();
        ui.stripHold = performer.stripHold();
        ui.stripScratch = performer.stripScratch();
    };
    surface_->exitToBootmenu = context_.exitToBootmenu;
    // STRIP QUICK MAP: the surface's MODE hold arms it; SystemArea maps (AppContext::rememberStrip).
    context_.stripQuickMap.armed = [this] { return surface_->router().stripMapArmed(); };
    context_.stripQuickMap.hold = [this] { return surface_->router().stripMapHold(); };
    context_.stripQuickMap.used = [this] { surface_->router().stripMapUsed(); };
    context_.stripQuickMap.mode = [this] { return surface_->performer().stripMode(); };
    surface_->router().stripMapHint = [this] {
        const bool user2 = surface_->performer().stripMode() == static_cast<int>(model::ribbon::Mode::User2);
        shell_->showToast(user2 ? "Turn a control to map to USER 2. Let go to edit"
                                : "Turn a control to map to USER 1. Let go to edit");
    };
    context_.motionGesture = [this](std::string_view key, base::Scope scope, double value)
    {
        if (const auto* p = params::find(key); p && p->has(params::kStripTarget))
            context_.rememberStrip(std::string(key));
        surface_->motionGesture(key, scope, value);
    };
    values_.motionGesture = context_.motionGesture;
    values_.devicesRemoved = [this](int n) {
        char text[64];
        std::snprintf(text, sizeof text, "A deck takes %d devices: %d removed", model::DeckTrack::kMaxDevices, n);
        shell_->showToast(text);
    };
    values_.generatePart = [this] { return shell_->state().generatePart; };
    values_.muteMemory = [this] {
        return model::mutes::memoryOf(static_cast<int>(std::lround(context_.settings->get("seq.muteMemory", 0))));
    };
    context_.motionMoving = [this](int scene, int pattern, int track, std::string_view key) {
        return surface_->recorder().moving(scene, pattern, track, key);
    };
    values_.motionMoving = context_.motionMoving;
    values_.motionTaken = [this](int scene, int pattern, int track, std::string_view key) {
        return surface_->recorder().takenOver(scene, pattern, track, key);
    };
    surface_->restPluginLane = [this](int scene, int track, std::string_view key, bool taken, bool on) {
        using Instance = plugin::clap::Instance;
        if (context_.plugins != nullptr)
            context_.plugins->setMotionRest(scene, track, key, taken ? Instance::MotionTaken : Instance::MotionLive, on);
    };
    surface_->recorder().keepsNote = [this](int scene, int track, int played, int held) {
        return context_.plugins != nullptr && context_.plugins->keepsNote(scene, track, played, held);
    };
    surface_->performer().keepsNote = surface_->recorder().keepsNote;
    registerAreas(router_, context_);
    midiMap_ = std::make_unique<MidiMap>(context_);
    shell_->midiMap = midiMap_.get();
}

GuiHost::~GuiHost() = default;

bool GuiHost::allowBootmenuExit()
{
    if (! context_.exitToBootmenu || shell_->popupOpen())
        return false;
    if (context_.projectChangeBlocked)
        if (const auto reason = context_.projectChangeBlocked(); ! reason.empty())
        {
            shell_->showToast(reason);
            return false;
        }
    return true;
}

// A button, control, pad or touch: false when it only ended the film or the screen saver.
bool GuiHost::operation(double nowMs)
{
    const bool film = filmShowing_;
    // Before the first picture it was not meant for the film: a start menu starts DriftOS when a key goes down, and that
    // key is often still down when the panel is first read.
    if (film && film_->onScreen() >= 0)
    {
        APP_LOG_INFO("film", "skipped at picture %d", film_->onScreen());
        endFilm(nowMs);
    }
    const bool awake = context_.power == nullptr || context_.power->operation(nowMs);
    return awake && ! film;
}

// A knob with a position tells it as soon as the panel is first read: that is where it stands and no operation. True
// once it has gone a fiftieth of its way from there, far more than a knob at rest trembles.
bool GuiHost::filmKnobTurned(const hal::ControlEvent& e)
{
    const auto control = static_cast<std::size_t>(e.control);
    if (control >= filmKnobs_.size())
        return false;
    auto& stood = filmKnobs_[control];
    if (stood < 0)
        stood = std::max<std::int16_t>(e.value, 0);
    return std::abs(e.value - stood) * 50 > hal::info(e.control).maxValue;
}

bool GuiHost::admit(const hal::ControlEvent& e, double nowMs)
{
    using K = hal::ControlEvent::Kind;
    if (e.kind == K::Touch && e.control == hal::Control::Screen)
    {
        if (e.value == gui::touch::kDown)
        {
            swallowTouch_ = ! operation(nowMs);
            return ! swallowTouch_;
        }
        if (swallowTouch_) // the rest of the touch that woke the screen or ended the film
        {
            if (e.value == gui::touch::kUp)
                swallowTouch_ = false;
            return false;
        }
        return true;
    }
    if (e.kind == K::Release)
    {
        if (e.control == swallowControl_)
        {
            swallowControl_ = hal::Control::Count;
            return false; // the release of the press that did
        }
        return true;
    }
    if ((e.kind == K::Pressure || e.kind == K::Value) && e.control == swallowControl_)
        return false; // the rest of it: a pad's pressure, the finger's way along the strip
    if (e.kind == K::Pressure)
        return true;
    if (filmShowing_ && e.kind == K::Value && e.control != hal::Control::Strip)
    {
        if (filmKnobTurned(e))
            operation(nowMs);
        return true; // where a knob stands counts, film or not
    }
    if (! operation(nowMs))
    {
        if (e.kind == K::Press || e.kind == K::Touch) // the strip's touch too: until it lifts
            swallowControl_ = e.control;
        return false; // the operation that ends the screen saver does nothing else (manual p.43), nor does the film's
    }
    return true;
}

std::uint32_t GuiHost::textFocus() const noexcept
{
    const auto* popup = shell_->topPopup();
    return ! blanked_ && ! filmShowing_ && popup && popup->hasTextField() ? popup->serial : 0;
}

void GuiHost::textInput(std::uint32_t focus, std::string_view text, gui::TextKey key, double nowMs)
{
    if (! focus || focus != drawnTextFocus_ || focus != textFocus() || ! operation(nowMs))
        return;
    shell_->setNow(nowMs);
    if (text.empty())
        shell_->textKey(key);
    else
        shell_->typeText(text);
}

void GuiHost::control(const hal::ControlEvent& e, double nowMs)
{
    if (! admit(e, nowMs))
        return;
    if (context_.decks != nullptr)
        context_.decks->inputAt(e.timeNs);
    midiMap_->control(e, nowMs);
    surface_->control(e, nowMs); // the physical UI decides what reaches the engine and the shell
}

void GuiHost::touch(const hal::TouchEvent& t, double nowMs)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = t.kind == hal::TouchEvent::Kind::Down ? gui::touch::kDown
              : t.kind == hal::TouchEvent::Kind::Move ? gui::touch::kDrag
                                                      : gui::touch::kUp;
    e.x = static_cast<std::int16_t>(t.x);
    e.y = static_cast<std::int16_t>(t.y);
    e.rawX = static_cast<std::int16_t>(t.rawX);
    e.rawY = static_cast<std::int16_t>(t.rawY);
    e.timeNs = t.timeNs;
    e.source = hal::kSourceVirtual;
    if (! admit(e, nowMs))
        return;
    if (context_.decks != nullptr)
        context_.decks->inputAt(e.timeNs);
    midiMap_->control(e, nowMs);
    surface_->control(e, nowMs); // update direct-pad capture as soon as a touch opens or closes an editor
}

bool GuiHost::ensureRenderer(hal::RenderSurface& surface, std::string& error)
{
    if (renderer_ && surface.size() == surfaceSize_)
        return true;
    surfaceSize_ = surface.size();
    // The largest canvas scale with an offline atlas that fits the surface.
    const float scale = surfaceSize_.width >= 1280 && surfaceSize_.height >= 768 ? 1.0f : 0.625f;
    if (! atlas_.loaded() && context_.atlas != nullptr && context_.atlas->loaded() && context_.atlas->scale() == scale)
        atlas_ = std::move(*context_.atlas);
    if (! atlas_.loaded() || atlas_.scale() != scale)
        if (! atlas_.loadFrom(atlasDir_, scale, error))
            return false;
    canvasW_ = static_cast<int>(1280 * scale + 0.5f); // lint-ok: the canvas size
    canvasH_ = static_cast<int>(768 * scale + 0.5f);  // lint-ok: the canvas size
    if (surface.backend() == hal::RenderBackend::Gles2)
    {
        presenter_ = nullptr;
        renderer_ = gui::makeGlesRenderer(surface, atlas_, error);
        if (! renderer_)
            return false;
        APP_LOG_INFO("gui", "%s", renderer_->describe().c_str());
        return true;
    }
    auto presenter = std::make_unique<Presenter>(canvasW_, canvasH_);
    presenter_ = presenter.get();
    renderer_ = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas_), std::move(presenter), &atlas_);
    if (! renderer_)
    {
        error = "no software renderer";
        return false;
    }
    renderer_->setDamageTracking(false); // enabled for small text updates in frame()
    APP_LOG_INFO("gui", "canvas %d x %d (atlas %.3f) in a %d x %d surface", canvasW_, canvasH_,
                 static_cast<double>(scale), surfaceSize_.width, surfaceSize_.height);
    return true;
}

bool GuiHost::frame(hal::RenderSurface& surface, double nowMs)
{
    // Diagnostics: the frame's start, and whether the tick before drew (an interval only between consecutive frames).
    const std::int64_t startNs = frameStats_ ? base::os::monotonicNs() : 0;
    const bool tickBeforeDrew = lastTickDrew_;
    lastTickDrew_ = false;
    shell_->setNow(nowMs);
    auto& state = shell_->state();
    const bool wasPlaying = state.playing;
    if (context_.midi != nullptr) // the status row's IN and OUT
    {
        const auto passed = context_.midi->ports().traffic();
        if (std::exchange(midiInSeen_, passed.in) != passed.in)
            state.midiInAtMs = nowMs;
        if (std::exchange(midiOutSeen_, passed.out) != passed.out)
            state.midiOutAtMs = nowMs;
    }
    // While a browser watches the Web Display, the screen draws at most 30 frames a second: a tick that comes sooner
    // than a 30 Hz frame after the last drawn one (less half a tick) waits. On a 60 Hz display that is every other
    // tick, and a tick after a frame that ran late draws at once, so a heavy frame does not cost a second one. The
    // viewer may skip captures under audio load. Input and the engine's feed are still taken every tick.
    const bool paced = ! blanked_ && drawn_ > 0 && nowMs - lastDrawnMs_ < watchedGapMs_ &&
                       context_.webDisplay != nullptr && context_.webDisplay->watching();
    engine::UiFeed feed {};
    const bool live = engine_ != nullptr;
    if (live)
    {
        engine_->collect();
        // A skipped tick still needs current transport and input, but must not clear peaks before a bar can show them.
        feed = paced ? engine_->feed() : engine_->takeFeed();
        supplyFeeds(shell_->feeds(), feed);
        shell_->feeds().pollMidi(nowMs);
    }
    const auto* plugins = context_.plugins;
    const auto pluginScan = plugins != nullptr ? plugins->scanGeneration() : 0;
    fillUiState(state, bus_.project(), live ? &feed : nullptr,
                static_cast<const gui::popups::InputSourcesView*>(router_.view(gui::popups::kInputSourcesView)),
                plugins != nullptr ? plugins->scanner() : nullptr);
    pattern_ = state.pattern - 1;
    for (int t = 0; t < base::kTracks; ++t) // a tile's M badge: REC colour while a move records, dim while taken over
        if (auto& s = state.tracks[static_cast<std::size_t>(t)]; s.motion != 0)
        {
            const auto& rec = surface_->recorder();
            s.motion = rec.moving(state.scene - 1, pattern_, t, {})     ? 3
                       : rec.takenOver(state.scene - 1, pattern_, t, {}) ? 4
                                                                         : s.motion;
        }
    if (context_.plugins != nullptr && live)
        context_.plugins->takeMotion(feed.scene, [&](int track, const domain::PluginTarget& target, double value) {
            surface_->motionGesture(target, feed.scene, track, value, nowMs);
        });
    const bool input = surface_->frame(nowMs, live ? &feed : nullptr);
    router_.frame(nowMs);
    midiMap_->frame();
    if (context_.power != nullptr)
        context_.power->frame(nowMs, live ? &feed : nullptr);
    // SCREEN SAVER: one dark frame, then nothing until an operation wakes the screen (redrawn in full).
    const bool blank = context_.power != nullptr && context_.power->dimmed();
    if (blank && blanked_)
        return false;
    const bool unblank = ! blank && blanked_;
    const bool moving = live && (feed.playing || wasPlaying); // draw the frame that clears playback
    // Input and transport updates can be reported for just one tick. Keep them until one draws.
    redrawPending_ = redrawPending_ || input || moving;
    if (filmShowing_)
    {
        if (blank)
            endFilm(nowMs);
        else if (const auto drew = filmFrame(surface, nowMs, startNs, tickBeforeDrew))
            return *drew;
    }
    else if (film_ != nullptr && filmDrawnOver_ && film_->atRest())
        film_.reset(); // not before: until then the renderer may draw the film's last picture again, for a capture
    // Count opportunities before the dirty check. A delayed UI loop cannot skip pixels to catch up.
    const auto scrollTick = textScrollCadence_.atFrame(visibleFrame_);
    if (! blank)
        ++visibleFrame_;
    if (paced && ! blank)
        return false;
    // A completed scan can resolve a HOME plug-in name while the display is idle.
    if (! blank && ! unblank && pluginScan == drawnPluginScan_ && ! shell_->dirty(nowMs, scrollTick) &&
        ! redrawPending_ && drawn_ > 0)
        return false;
    std::string error;
    if (! ensureRenderer(surface, error))
    {
        if (! atlasFailed_)
            APP_LOG_ERROR("gui", "renderer: %s", error.c_str());
        atlasFailed_ = true;
        return false;
    }
    dl_.clear();
    if (blank)
        dl_.fill({0, 0, 1280, 768}, 0xFF000000u); // lint-ok: the canvas
    else
        shell_->frame(dl_, nowMs, atlas_.scale(), scrollTick);
    if (unblank)
        renderer_->invalidate();
    blanked_ = blank;
    if (presenter_ != nullptr)
        presenter_->setSurface(&surface);
    render(nowMs, startNs, tickBeforeDrew);
    filmDrawnOver_ = true;
    if (! blank)
        drawnPluginScan_ = pluginScan;
    redrawPending_ = false;
    return true;
}

void GuiHost::render(double nowMs, std::int64_t startNs, bool tickBeforeDrew)
{
    if (presenter_ != nullptr)
        renderer_->setDamageTracking(dl_.scrollingText());
    const std::int64_t renderNs = frameStats_ ? base::os::monotonicNs() : 0;
    gui::FrameTiming timing;
    auto* web = context_.webDisplay;
    drawnTextFocus_ = textFocus();
    if (auto* capture = web ? web->beginCapture(drawn_ + 1) : nullptr)
    {
        if (renderer_->renderAndCapture(dl_, timing, *capture))
            web->finishCapture(drawn_ + 1, drawnTextFocus_);
    }
    else
        renderer_->render(dl_, timing);
    ++drawn_;
    if (frameStats_)
    {
        FrameSample sample;
        sample.intervalNs = tickBeforeDrew ? static_cast<std::int64_t>(std::llround((nowMs - lastDrawnMs_) * 1e6)) : -1;
        sample.buildNs = renderNs - startNs;
        sample.totalNs = base::os::monotonicNs() - startNs;
        sample.screenPixels = static_cast<long>(renderer_->width()) * renderer_->height();
        frameStats_->add(sample, timing);
    }
    lastTickDrew_ = true;
    lastDrawnMs_ = nowMs;
}

void GuiHost::playFilm(std::unique_ptr<gui::film::Player> film)
{
    film_ = std::move(film);
    filmShowing_ = film_ != nullptr;
    filmDrawnOver_ = false;
    filmKnobs_.fill(-1);
    surface_->holdPads(filmShowing_);
}

void GuiHost::filmPresented(double nowMs)
{
    if (filmShowing_)
        film_->firstPresented(nowMs);
}

void GuiHost::endFilm(double nowMs)
{
    if (! filmShowing_)
        return;
    filmShowing_ = false;
    surface_->holdPads(false);
    film_->stop();
    filmHome_.reset();
    filmHomePixels_ = {};
    shell_->uncovered(nowMs);
    if (renderer_)
        renderer_->invalidate();
    redrawPending_ = true;
}

std::optional<bool> GuiHost::filmFrame(hal::RenderSurface& surface, double nowMs, std::int64_t startNs, bool tickBeforeDrew)
{
    using gui::film::Player;
    std::string error;
    // First, because it takes its time once: the film's clock starts with its first picture.
    const bool fits = ensureRenderer(surface, error) && canvasW_ == Player::kWidth && canvasH_ == Player::kHeight;
    const auto show = fits ? film_->frame(nowMs) : Player::Show::Over;
    if (show == Player::Show::Over)
    {
        endFilm(nowMs);
        return std::nullopt;
    }
    const bool drew = show == Player::Show::Next;
    if (drew)
    {
        dl_.clear();
        dl_.image({0, 0, 1280, 768}, film_->image()); // lint-ok: the canvas
        if (presenter_ != nullptr)
            presenter_->setSurface(&surface);
        render(nowMs, startNs, tickBeforeDrew);
    }
    // The splash needs HOME: once, soon after the first picture, then again when something on it changed. A frame without
    // a new picture has time for it. A machine too slow to leave such a frame loses a picture or two to it instead.
    if (filmHome_ == nullptr)
        filmSinceMs_ = nowMs;
    constexpr int kHomeByPicture = 15;
    constexpr double kHomeEveryMs = 400;
    const bool due = filmHome_ == nullptr
                         ? film_->onScreen() >= (drew ? kHomeByPicture : 0)
                         : ! drew && nowMs - filmHomeMs_ >= kHomeEveryMs && (redrawPending_ || shell_->dirty(filmSinceMs_));
    if (due && film_->wantsHome())
    {
        filmHomeMs_ = nowMs;
        showFilmHome();
    }
    return drew;
}

void GuiHost::showFilmHome()
{
    if (filmHome_ == nullptr)
    {
        filmHome_ = gui::makeCpuRenderer(gui::makeSoftRasterizer(atlas_), gui::makeMemoryPresenter(canvasW_, canvasH_), &atlas_);
        shell_->uncovered(filmSinceMs_); // nothing half faded in
    }
    filmHomeList_.clear();
    shell_->frame(filmHomeList_, filmSinceMs_, atlas_.scale(), textScrollCadence_.atFrame(visibleFrame_));
    redrawPending_ = false;
    gui::FrameTiming timing;
    if (filmHome_->render(filmHomeList_, timing) && timing.damagedPixels != 0 && filmHome_->readPixels(filmHomePixels_))
        film_->setHome(filmHomePixels_);
}

void GuiHost::setFrameDiagnostics(bool on)
{
    if (on && ! frameStats_)
        frameStats_ = std::make_unique<FrameStats>(refreshHz_);
    else if (! on)
        frameStats_.reset();
}

void GuiHost::reportFrameStats() const
{
    if (! frameStats_)
        return;
    const auto renderer = renderer_ ? renderer_->name() : std::string_view("none");
    for (const auto& line : frameStats_->summary(renderer))
        APP_LOG_INFO("gui", "%s", line.c_str());
}

bool GuiHost::canIdle() const noexcept
{
    return ! filmShowing_ && ! redrawPending_ && ! surface_->lampsAnimating() && (blanked_ || ! shell_->textScrollPending());
}

bool GuiHost::captureFrame(gui::FrameCapture& out) const
{
    return renderer_ && drawn_ > 0 && renderer_->captureLast(out);
}

bool GuiHost::writeScreenshot(const std::string& path) const // rt-ok: message thread, on request
{
    if (! renderer_ || drawn_ == 0)
        return false;
    // Soft: the canvas; GLES2: the whole surface, read back from the GPU.
    std::vector<std::uint32_t> gpu;
    int w = canvasW_, h = canvasH_;
    const std::vector<std::uint32_t>* px = nullptr;
    if (presenter_ != nullptr)
        px = &presenter_->canvas();
    else
    {
        if (! renderer_->readPixels(gpu))
            return false;
        w = renderer_->width();
        h = renderer_->height();
        px = &gpu;
    }
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr)
        return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<unsigned char> row(static_cast<std::size_t>(w) * 3);
    bool ok = true;
    for (int y = 0; y < h && ok; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            const std::uint32_t c = (*px)[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            row[static_cast<std::size_t>(x) * 3 + 0] = static_cast<unsigned char>(c >> 16);
            row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<unsigned char>(c >> 8);
            row[static_cast<std::size_t>(x) * 3 + 2] = static_cast<unsigned char>(c);
        }
        ok = std::fwrite(row.data(), 1, row.size(), f) == row.size();
    }
    return std::fclose(f) == 0 && ok;
}
} // namespace app
