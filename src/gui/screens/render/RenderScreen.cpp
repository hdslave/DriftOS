// RENDER AUDIO (07-ui-design/screens/project.md "Layout — RENDER AUDIO", UID-858…860; 03-ui/screens.md
// RENDER; REN-001…005, ARR-009). Screen id `project.renderAudio` (the PROJECT list's row 7 opens it; the id the
// PROJECT screen already used), template grid, breadcrumb HOME › PROJECT › RENDER AUDIO, slot A = BACK. Moved here from
// ui/screens/project (where it was laid out behind flag `render`) and wired to the offline render through
// RenderHost (the RenderService in the product).
//   - RENDERED TARGET: the four stereo output pairs (OUT1-2 MASTER on by default) and INDIVIDUAL TRACKS
//     1–16 in pad order (empty tracks disabled: in the current scene, or with ARRANGEMENT in every scene of the song).
//     Each enabled pair captures the pattern or arrangement through its scene routing. Individual tracks render the
//     same pattern or arrangement through their own inserts (REN-001).
//   - RENDER MODE PATTERN | ARRANGEMENT (disabled while the arrangement is empty), REMAINDER CUT | WRAP | LEAVE
//     (render.remainder, REN-002), DESTINATION LIBRARY | EXTERNAL | TO TRACK (REN-003/004; TO TRACK needs one empty
//     track per file: the summary says so in `warn` and RENDER is disabled. EXTERNAL is a USB stick: RENDER says when
//     none is in, and asks which one when there are several).
//   - Knobs: REPEATS (render.repeats walked 1×, 2×, 4×, 8×; disabled in ARRANGEMENT), BIT DEPTH (render.bitDepth,
//     `16-bit` / `24-bit` / `32-bit float`), NORMALIZE (render.normalize, REN-010).
//   - RENDER → the blocking Progress with CANCEL (live output muted meanwhile, REN-005); the end is a Toast with the
//     file count and the last file's analysis (peak, bars / BPM: REN-020/021); a failure or a cancel says so.
//   - Rotary: the tracks in pad order, then MIX, then the right column, then RENDER; push toggles / selects / renders.
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/Segmented.h"

#include "base/Limits.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace gui::screens
{

namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr std::string_view kModes[] = {"PATTERN", "ARRANGEMENT"};
constexpr std::string_view kRemainders[] = {"CUT", "WRAP", "LEAVE"};
constexpr std::string_view kDestinations[] = {"LIBRARY", "EXTERNAL", "TO TRACK"};
constexpr std::string_view kBitDepths[] = {"16-bit", "24-bit", "32-bit float"};
constexpr std::string_view kRepeatsText[] = {"1\xC3\x97", "2\xC3\x97", "4\xC3\x97", "8\xC3\x97"};
constexpr int kRepeats[] = {1, 2, 4, 8};
constexpr RectF kRender {1072, 520, 192, 88};
constexpr RectF mixToggle(int i) noexcept
{
    return {32 + 188 * static_cast<float>(i), 212, 180, 60};
}
constexpr RectF trackToggle(int t) noexcept // pad order: 13–16 on top
{
    return {32 + 188 * static_cast<float>((t - 1) % 4), 316 + 68 * static_cast<float>(3 - (t - 1) / 4), 180, 60};
}
constexpr RectF kSegments[3] = {{808, 200, 456, 56}, {808, 304, 456, 56}, {808, 408, 456, 56}};
constexpr const char* kTrackLabels[] = {"TRACK 1",  "TRACK 2",  "TRACK 3",  "TRACK 4",  "TRACK 5",  "TRACK 6",
                                        "TRACK 7",  "TRACK 8",  "TRACK 9",  "TRACK 10", "TRACK 11", "TRACK 12",
                                        "TRACK 13", "TRACK 14", "TRACK 15", "TRACK 16"};
// Focus order (project.md "Interactions"): the tracks in pad order, then MIX, then the right column, then RENDER.
constexpr double kClipShown = 0.05; // dB: less than the message's one decimal
constexpr int kFocusCount = base::kTracks + 4 + 3 + 1, kFocusMix = base::kTracks, kFocusMode = 20, kFocusRemainder = 21,
              kFocusDestination = 22, kFocusRender = 23;
constexpr int trackAtFocus(int f) noexcept // focus 0–15 → track 1–16 in pad order
{
    return 13 - 4 * (f / 4) + f % 4;
}

// The screen's choices for the session (OUT1-2 MASTER on by default; kept while the app runs).
struct Memory
{
    std::uint8_t mix = 1;
    std::uint16_t tracks = 0;
    int mode = 0, destination = 0, focus = 0;
};
Memory& memory()
{
    static Memory m;
    return m;
}

class RenderAudio final : public Widget, public StripOwner
{
public:
    explicit RenderAudio(const BodyArgs& a) noexcept : shell_(a.host)
    {
        if (const auto* h = renderHost())
            seenFinished_ = h->status().finished;
    }
    RectF bounds() const noexcept override { return {16, L::contentTop, 1248, L::contentH}; }
    int focus() const noexcept { return memory().focus; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        auto& mem = memory();
        poll();
        if (! arrangementAvailable())
            mem.mode = 0;
        const int focus = mem.focus;
        draw::plotPanel(dl, p, {16, 152, 776, 456}, tk::radiusM);
        dl.stroke({16.5f, 152.5f, 775, 455}, p.border, 1, tk::radiusM);
        caption(dl, ctx, 32, 172, 744, "RENDERED TARGET", p.surface1);
        // 16 lpx above its toggles, as INDIVIDUAL TRACKS and the right column's captions sit above theirs.
        caption(dl, ctx, 32, 196, 744, "MIX", p.surface1);
        static constexpr std::string_view mix[4][2] = {
            {"OUT1-2", "MASTER"}, {"OUT3-4", {}}, {"OUT5-6", {}}, {"OUT7-8", {}}};
        for (int i = 0; i < 4; ++i)
            ledToggle(dl, ctx, mixToggle(i), mix[i][0], mix[i][1], (mem.mix >> i & 1u) != 0,
                      false, focus == kFocusMix + i);
        caption(dl, ctx, 32, 300, 744, "INDIVIDUAL TRACKS", p.surface1);
        const auto usable = usableTracks();
        for (int f = 0; f < base::kTracks; ++f)
        {
            const int t = trackAtFocus(f);
            ledToggle(dl, ctx, trackToggle(t), kTrackLabels[t - 1], {}, (mem.tracks >> (t - 1) & 1u) != 0,
                      (usable >> (t - 1) & 1u) == 0, focus == f);
        }
        static constexpr std::string_view captions[3] = {"RENDER MODE", "REMAINDER", "DESTINATION"};
        const std::span<const std::string_view> items[3] = {kModes, kRemainders, kDestinations};
        const int selected[3] = {mem.mode, remainder(), mem.destination};
        const std::uint32_t disabled[3] = {arrangementAvailable() ? 0u : 2u, wraps() ? 0u : 2u, 0u};
        for (int k = 0; k < 3; ++k)
        {
            caption(dl, ctx, 808, kSegments[k].y - 16, 456, captions[k], p.bg);
            SegmentedModel m {items[k], selected[k], disabled[k], {}, 0,
                              focus == kFocusMode + k};
            Segmented::draw(dl, ctx, kSegments[k], m);
        }
        const int files = targets();
        const int free = mem.destination == 2 ? freeTracks() : 0;
        bool blocked = files == 0;
        std::uint32_t ink = p.text2;
        if (files == 0)
            summary_.set("Choose at least one target");
        else if (mem.destination == 2 && free < files)
        {
            summary_.format("Needs %d empty track%s without steps, %d free", files, files == 1 ? "" : "s", free);
            ink = p.warn;
            blocked = true;
        }
        else
        {
            const auto where = mem.destination == 2 ? std::string_view("empty tracks") : destination();
            summary_.format("%d file%s \xE2\x86\x92 %.*s", files, files == 1 ? "" : "s", static_cast<int>(where.size()),
                            where.data());
        }
        dl.text(808, 492, Align::Left, TextStyleId::Body, ink, summary_.view());
        Button::draw(dl, ctx, kRender, {"RENDER", ButtonStyle::Primary, blocked || busy(), false, focus == kFocusRender});
    }

    bool dirty(double) const override { return busy() || progress_ != nullptr; }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (shell_ == nullptr)
            return false;
        auto& mem = memory();
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            mem.focus = std::clamp(mem.focus + e.value, 0, kFocusCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            activate(mem.focus, -1);
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        for (int f = 0; f < base::kTracks; ++f)
            if (contains(trackToggle(trackAtFocus(f)), x, y))
            {
                activate(f, -1);
                return true;
            }
        for (int i = 0; i < 4; ++i)
            if (contains(mixToggle(i), x, y))
            {
                activate(kFocusMix + i, -1);
                return true;
            }
        for (int k = 0; k < 3; ++k)
            if (contains(kSegments[k], x, y))
            {
                const int n = k == 0 ? 2 : 3;
                activate(kFocusMode + k,
                         std::clamp(static_cast<int>((x - kSegments[k].x) / (kSegments[k].w / static_cast<float>(n))),
                                    0, n - 1));
                return true;
            }
        if (contains(kRender, x, y))
        {
            activate(kFocusRender, -1);
            return true;
        }
        return false;
    }

    // --- StripOwner: REPEATS as 1× / 2× / 4× / 8×, BIT DEPTH spelled out (project.md "Knob strip") -----------------
    void stripColumn(int column0, ParamColumnModel& c) const override
    {
        if (c.spec == nullptr)
            return;
        if (column0 == 0)
        {
            c.valueText = kRepeatsText[repeatIndex()];
            c.stepped = true;
            c.disabled = memory().mode == 1; // ARRANGEMENT renders the song once
        }
        else if (column0 == 1)
            c.valueText = kBitDepths[std::clamp(static_cast<int>(std::lround(c.value)), 0, 2)];
    }
    bool stripTurn(int column0, const ColumnSpec&, int detents, bool) override
    {
        if (column0 != 0 || shell_ == nullptr)
            return false;
        const int i = std::clamp(repeatIndex() + detents, 0, 3);
        if (shell_->values().spec("render.repeats") != nullptr)
            shell_->values().set("render.repeats", 0, static_cast<float>(kRepeats[i]));
        return true;
    }

private:
    float value(std::string_view id) const { return renderValue(shell_, id); }
    const RenderHost* renderHost() const
    {
        const auto* v = shell_ != nullptr ? shell_->viewAs<RenderView>("render") : nullptr;
        return v != nullptr ? v->host : nullptr;
    }
    RenderHost* renderHost()
    {
        const auto* v = shell_ != nullptr ? shell_->viewAs<RenderView>("render") : nullptr;
        return v != nullptr ? v->host : nullptr;
    }
    int repeatIndex() const
    {
        const int r = static_cast<int>(std::lround(value("render.repeats")));
        return r >= 8 ? 3 : r >= 4 ? 2 : r >= 2 ? 1 : 0;
    }
    // WRAP puts a loop's tail on its start. A song does not loop: its tail stays at its end, as LEAVE keeps it.
    static bool wraps() { return memory().mode == 0; }
    int remainder() const
    {
        const int r = std::clamp(static_cast<int>(std::lround(value("render.remainder"))), 0, 2);
        return r == 1 && ! wraps() ? 2 : r;
    }
    bool arrangementAvailable() const
    {
        const auto* v = shell_ != nullptr ? shell_->viewAs<ArrangerView>("arranger") : nullptr;
        return v != nullptr && ! v->rows.empty();
    }
    bool busy() const
    {
        const auto* h = renderHost();
        return h != nullptr && h->status().busy;
    }
    std::string_view destination() const
    {
        const auto* h = renderHost();
        if (h == nullptr)
            return memory().destination == 1 ? std::string_view("USB / Samples / RenderedAudio")
                                             : std::string_view("Library / RenderedAudio");
        return h->destinationName(memory().destination == 1);
    }
    // The tracks with something to render (bit t-1): of the current scene, or of the song's scenes with ARRANGEMENT.
    std::uint16_t usableTracks() const
    {
        if (shell_ == nullptr)
            return 0xFFFF;
        if (const auto* h = renderHost(); h != nullptr && memory().mode == 1)
            return h->songTracks();
        std::uint16_t tracks = 0;
        for (int t = 0; t < base::kTracks; ++t)
            if (shell_->state().tracks[static_cast<std::size_t>(t)].hasContent)
                tracks = static_cast<std::uint16_t>(tracks | 1u << t);
        return tracks;
    }
    std::uint16_t chosenTracks() const { return static_cast<std::uint16_t>(memory().tracks & usableTracks()); }
    int targets() const
    {
        auto& mem = memory();
        int n = 0;
        for (int i = 0; i < 4; ++i)
            n += static_cast<int>(mem.mix >> i & 1u);
        return n + std::popcount(chosenTracks());
    }
    // The tracks of the current scene TO TRACK may put the files on (REN-004).
    int freeTracks() const
    {
        const auto* h = renderHost();
        return h != nullptr ? h->freeTracks((shell_->state().scene - 1) & (base::kScenes - 1)) : 0;
    }
    void activate(int f, int segment)
    {
        auto& mem = memory();
        mem.focus = f;
        if (f < base::kTracks)
        {
            const int t = trackAtFocus(f);
            if ((usableTracks() >> (t - 1) & 1u) != 0)
                mem.tracks = static_cast<std::uint16_t>(mem.tracks ^ (1u << (t - 1)));
        }
        else if (f < kFocusMode)
        {
            mem.mix = static_cast<std::uint8_t>(mem.mix ^ (1u << (f - kFocusMix)));
        }
        else if (f == kFocusMode)
        {
            const int want = segment >= 0 ? segment : (mem.mode + 1) % 2;
            mem.mode = want == 1 && ! arrangementAvailable() ? 0 : want;
        }
        else if (f == kFocusRemainder)
        {
            if (segment == 1 && ! wraps())
                return;
            int want = segment >= 0 ? segment : (remainder() + 1) % 3;
            if (want == 1 && ! wraps())
                want = 2;
            if (shell_->values().spec("render.remainder") != nullptr)
                shell_->values().set("render.remainder", 0, static_cast<float>(want));
        }
        else if (f == kFocusDestination)
            mem.destination = segment >= 0 ? segment : (mem.destination + 1) % 3;
        else
            render();
    }

    // EXTERNAL asks for its stick first: none says why, one is used, several are a choice.
    void render()
    {
        auto* host = renderHost();
        if (host == nullptr || memory().destination != 1 || targets() == 0 || busy())
            return start();
        std::string why;
        auto places = std::make_shared<std::vector<std::string>>(host->usbTargets(why));
        if (places->empty())
            return toast(std::move(why));
        const auto choose = [this](int index)
        {
            if (auto* h = renderHost())
                h->chooseUsbTarget(index);
            start();
        };
        if (places->size() == 1)
            return choose(0);
        ListRequest r;
        r.title = "RENDER TO";
        for (std::size_t i = 0; i < places->size(); ++i)
            r.items.push_back({.label = (*places)[i], .value = static_cast<int>(i)});
        r.current = 0;
        r.onChoose = [choose, places](int index, const ListItem&) { choose(index); }; // keep the labels alive
        shell_->showList(std::move(r));
    }

    // The batch: MIX first, then the tracks in number order; one job each (REN-001). The domain builds the jobs.
    void start()
    {
        auto& mem = memory();
        const int files = targets();
        if (files == 0 || busy())
            return;
        auto* host = renderHost();
        if (host == nullptr)
        {
            toast("Rendering is not available");
            return;
        }
        if (mem.destination == 2 && freeTracks() < files)
            return;
        RenderRequest req;
        req.mix = (mem.mix & 1u) != 0;
        req.directOutputs = static_cast<std::uint8_t>(mem.mix >> 1u);
        req.arrangement = mem.mode == 1;
        req.tracks = chosenTracks();
        req.repeats = kRepeats[repeatIndex()];
        req.destination = mem.destination;
        req.scene = (shell_->state().scene - 1) & (base::kScenes - 1);
        req.pattern = (shell_->state().pattern - 1) & (base::kPatterns - 1);
        if (! host->start(req))
        {
            toast(host->status().error.empty() ? std::string("Render refused") : host->status().error);
            return;
        }
        ProgressRequest pr;
        pr.title = "RENDERING";
        pr.detail = files == 1 ? std::string("1 file") : std::to_string(files) + " files";
        pr.cancellable = true;
        pr.onCancel = [this]
        {
            progress_ = nullptr; // the popup closes itself
            if (auto* h = renderHost())
                h->cancel();
        };
        progress_ = shell_->showProgress(std::move(pr));
    }

    // Once per frame: the batch's progress into the popup, its end into a Toast.
    void poll() const
    {
        const auto* host = renderHost();
        if (host == nullptr)
            return;
        const auto& s = host->status();
        if (progress_ != nullptr && s.busy)
        {
            if (s.loading)
                detail_.set("Loading samples");
            else if (s.index < s.count)
                detail_.format("File %d of %d", s.index + 1, s.count);
            else
                detail_.set("Backing up the project"); // the files are written
            progress_->set(s.fraction, detail_.view());
        }
        if (s.finished == seenFinished_)
            return;
        seenFinished_ = s.finished;
        if (progress_ != nullptr)
        {
            progress_->done();
            progress_ = nullptr;
        }
        if (shell_ == nullptr)
            return;
        if (! s.cancelled && ! s.failed && ! s.missing.empty())
        {
            constexpr std::size_t kNamed = 3;
            MessageRequest m;
            m.icon = glyph::Kind::Caution;
            m.title = "RENDERED WITH GAPS";
            m.lines.emplace_back(s.written == 1 ? "Missing from the file:" : "Missing from the files:");
            for (std::size_t i = 0; i < std::min(s.missing.size(), kNamed); ++i)
                m.lines.push_back(s.missing[i]);
            if (s.missing.size() > kNamed)
                m.lines.push_back("and " + std::to_string(s.missing.size() - kNamed) + " more");
            if (s.clippedDb >= kClipShown)
            {
                char clipped[48];
                std::snprintf(clipped, sizeof clipped, "The loudest peak is clipped by %.1f dB.", s.clippedDb);
                m.lines.emplace_back(clipped);
            }
            m.buttons = {{"OK", ButtonStyle::Primary}};
            return shell_->showMessage(std::move(m));
        }
        std::string text;
        if (s.cancelled)
            text = "Render cancelled";
        else if (s.failed) // a box that stays: the reason, and what there is of the batch
        {
            MessageRequest m;
            m.icon = glyph::Kind::Caution;
            m.title = "RENDER FAILED";
            m.lines = {s.error};
            if (s.written > 0)
                m.lines.push_back(std::to_string(s.written) + " of " + std::to_string(s.count) + " files were written.");
            m.buttons = {{"OK", ButtonStyle::Primary}};
            return shell_->showMessage(std::move(m));
        }
        else
        {
            char buf[160];
            char clipped[40] = "";
            if (s.clippedDb >= kClipShown)
                std::snprintf(clipped, sizeof clipped, " (clipped by %.1f dB)", s.clippedDb);
            std::snprintf(buf, sizeof buf, "%d file%s rendered \xC2\xB7 peak %.1f dBFS%s \xC2\xB7 %.2f bars %.1f BPM",
                          s.written, s.written == 1 ? "" : "s", s.peakDb, clipped, s.bars, s.bpm);
            text = buf;
        }
        ToastRequest t;
        t.text = std::move(text);
        shell_->showToast(std::move(t));
    }
    void toast(std::string text) const
    {
        ToastRequest t;
        t.text = std::move(text);
        shell_->showToast(std::move(t));
    }
    void caption(DrawList& dl, const UiContext& ctx, float x, float y, float w, std::string_view text,
                 std::uint32_t bg) const
    {
        const float cw = ctx.measure ? ctx.measure(TextStyleId::Caption, text) : 8.0f * static_cast<float>(text.size());
        draw::captionLine(dl, ctx.palette, x, y, w, text, cw, bg);
    }
    // kit_global led_toggle: surface-2 (surface-1 disabled), LED (w − 24) × 4 at y + 7, one or two label lines. Two
    // lines sit 20 lpx apart about the middle of the room under the LED, so the gaps above, between and below them are
    // even (about 9 lpx each with Label's 10.9 lpx capitals); 16 lpx apart left 5 lpx between the lines.
    static void ledToggle(DrawList& dl, const UiContext& ctx, RectF r, std::string_view l1, std::string_view l2,
                          bool on, bool disabled, bool focused)
    {
        const auto& p = ctx.palette;
        dl.fill(r, disabled ? p.surface1 : p.surface2, tk::radiusS);
        draw::toggleLamp(dl, p, {r.x + 12, r.y + 7, r.w - 24, 4}, on && ! disabled, p.accent, disabled);
        const auto ink = disabled ? p.text3 : p.text1;
        if (l2.empty())
            dl.text(r.x + r.w / 2, CapMid{r.y + r.h / 2 + 4}, Align::Centre, TextStyleId::Label, ink, l1);
        else
        {
            const float room = (r.y + 11 + r.bottom()) / 2;
            dl.text(r.x + r.w / 2, CapMid{room - 10}, Align::Centre, TextStyleId::Label, ink, l1);
            dl.text(r.x + r.w / 2, CapMid{room + 10}, Align::Centre, TextStyleId::Label, ink, l2);
        }
        if (focused)
            draw::focusRing(dl, p, r, tk::radiusS);
    }

    ScreenHost* shell_;
    mutable Progress* progress_ = nullptr;
    mutable std::uint32_t seenFinished_ = 0;
    mutable FixedText<64> summary_;
    mutable FixedText<32> detail_;
};

std::unique_ptr<Widget> makeRenderAudio(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<RenderAudio>(a);
}
} // namespace

void registerRender(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("RenderAudio", &makeRenderAudio);
    screens.add(ScreenSpec {.id = "project.renderAudio",
                            .title = "RENDER AUDIO",
                            .parent = "project",
                            .body = BodyTemplate::Grid,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "RenderAudio",
                            .strip = {"RENDER AUDIO", {"render.repeats", "render.bitDepth", "render.normalize"}, 0}});
}
} // namespace gui::screens
