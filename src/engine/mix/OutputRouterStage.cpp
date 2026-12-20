#include "engine/mix/OutputRouterStage.h"

#include "engine/ExchangeBits.h"
#include "engine/mix/RouterKernels.h"

#include <array>
#include <cstring>
#include <utility>

namespace engine::mix
{
namespace
{
constexpr int kN = kBlockFrames;
constexpr int kPhonesBit = static_cast<int>(OutPort::Phones);
constexpr unsigned kPairMask = (1u << kRouterPairs) - 1u; // OUT 1-2 … 7-8

// Steady PHONES gain measured with a generated sine at every raw pot position.
// Interpolate the measured response in gain units; positions below the first point are silent.
struct OutputKnobPoint
{
    int position, gain;
};
constexpr OutputKnobPoint kOutputKnobPoints[] = {
    {4, 206}, {10, 241}, {13, 259}, {14, 269}, {15, 271},
    {20, 300}, {29, 353}, {30, 363}, {31, 365}, {45, 447},
    {46, 457}, {47, 459}, {60, 535}, {62, 551}, {63, 553},
    {76, 629}, {78, 645}, {79, 647}, {84, 676}, {91, 723},
    {93, 739}, {94, 741}, {212, 1438}, {224, 1531}, {242, 1727},
    {251, 1868}, {253, 1910}, {256, 1946}, {259, 2011}, {266, 2132},
    {268, 2179}, {269, 2183}, {281, 2390}, {284, 2454}, {285, 2458},
    {332, 3279}, {512, 6377}, {518, 6480}, {640, 8636}, {668, 9210},
    {683, 9727}, {696, 10327}, {715, 11390}, {755, 14165}, {767, 15099},
    {768, 15171}, {875, 22861}, {958, 29052}, {1005, 32767}, {1023, 32767},
};

constexpr auto kOutputKnobGains = [] {
    std::array<float, 1024> gains {};
    for (std::size_t k = 1; k < std::size(kOutputKnobPoints); ++k)
    {
        const auto [first, from] = kOutputKnobPoints[k - 1];
        const auto [last, to] = kOutputKnobPoints[k];
        const int span = last - first;
        for (int i = first; i <= last; ++i)
        {
            const int gain = from + ((i - first) * (to - from) + span / 2) / span;
            gains[static_cast<std::size_t>(i)] = static_cast<float>(gain) / 32767.0f;
        }
    }
    return gains;
}();

// An SP-16 project can select a cue on an output pair the current device lacks. Keep its saved cue and
// monitor MAIN until that pair becomes available. HeadphoneRouter still applies the current assign mode.
int availableCue(int cue, std::uint8_t ports) noexcept
{
    constexpr int out12 = static_cast<int>(Cue::Out12), mono1 = static_cast<int>(Cue::Mono1);
    if (cue < out12)
        return cue;
    const int pair = cue < mono1 ? cue - out12 : (cue - mono1) / 2;
    return (ports & (1u << pair)) != 0 ? cue : static_cast<int>(Cue::Master);
}

int toIndex(float v, int lo, int hi) noexcept
{
    if (! (v == v))
        return lo;
    const int i = static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
    return i < lo ? lo : (i > hi ? hi : i);
}
} // namespace

OutputRouterStage::OutputRouterStage() noexcept
{
    (void) outputTrimGain(0); // the lazy table, here (message thread)
    trim_.reset(outputTrimGain(1023));
    knob_.reset(kOutputKnobGains.back());
    gate_.reset(1.0f);
}

void OutputRouterStage::prepare(double sampleRate) noexcept
{
    router_.prepare(sampleRate, {});
    router_.setPresent(static_cast<std::uint8_t>(present_ & kPairMask));
    phones_.prepare(sampleRate);
    monitor_.prepare(sampleRate);
    trim_.reset(trim_.target());
    knob_.reset(knob_.target());
    gate_.reset(gate_.target());
    buses_ = {};
    outputs_ = {};
}

bool OutputRouterStage::set(RoutingParam p, base::Scope scope, float value) noexcept
{
    // Scene parameters need a scene; track parameters a scene and a track; project parameters ignore the scope.
    const bool sceneOk = scope.scene.valid();
    const bool trackOk = scope.isTrack();
    const auto sc = static_cast<std::size_t>(sceneOk ? scope.scene.value() : 0);
    const auto track = static_cast<std::size_t>(trackOk ? scope.track.value() : 0);
    const bool current = sceneOk && scope.scene.value() == scene_;
    switch (p)
    {
        case RoutingParam::AssignMode:
            if (! sceneOk)
                return false;
            mode_[sc] = static_cast<std::uint8_t>(toIndex(value, 0, 1));
            if (current)
            {
                const auto m = static_cast<AssignMode>(mode_[sc]);
                router_.setMode(m);
                phones_.setMode(m);
            }
            return true;
        case RoutingParam::OutAssign:
            if (! trackOk)
                return false;
            assign_[sc][track] = static_cast<std::uint8_t>(toIndex(value, 0, kOutAssigns - 1));
            if (current)
                applyTrackAssign(static_cast<int>(track));
            return true;
        case RoutingParam::HeadphoneCue:
            if (! sceneOk)
                return false;
            cue_[sc] = static_cast<std::uint8_t>(toIndex(value, 0, kCues - 1));
            if (current)
                phones_.setCue(availableCue(cue_[sc], present_));
            return true;
        case RoutingParam::MonitorLevel: monitor_.setLevel(value); return true;
        case RoutingParam::Monitor: monitor_.setOn(value >= 0.5f); return true;
        case RoutingParam::ThruBypass:
        {
            if (! trackOk)
                return false;
            auto& m = thruBypass_[sc];
            const auto bit = static_cast<std::uint16_t>(1u << track);
            m = static_cast<std::uint16_t>(value >= 0.5f ? (m | bit) : (m & ~bit));
            bypassDirty_ = bypassDirty_ || current;
            return true;
        }
        case RoutingParam::MainKnob:
        {
            const int i = toIndex(value, 0, 1023);
            const float gain = kOutputKnobGains[static_cast<std::size_t>(i)];
            knob_.setTarget(gain, 0);
            gate_.setTarget(gain > 0.0f ? 1.0f : 0.0f, 0);
            return true;
        }
        case RoutingParam::DirectAssign:
            if (! trackOk)
                return false;
            directAssign_[sc][track] = static_cast<std::uint8_t>(toIndex(value, 0, kOutAssigns - 1));
            if (current)
                applyTrackAssign(static_cast<int>(track));
            return true;
        case RoutingParam::Count: break;
    }
    return false;
}

void OutputRouterStage::applyTrackAssign(int track) noexcept
{
    const auto sc = static_cast<std::size_t>(scene_), t = static_cast<std::size_t>(track);
    const OutAssign direct = directAssignFromIndex(directAssign_[sc][t]);
    // The channels it needs (a pair or one): all played, else the track stays on its OUT ASSIGN.
    const unsigned need = direct.pair >= 0 ? 3u << (2 * direct.pair) : direct.mono >= 0 ? 1u << direct.mono : 0u;
    const bool there = need != 0 && (directPresent_ & need) == need;
    router_.setAssign(track, there ? direct : outAssignFromIndex(assign_[sc][t]));
}

void OutputRouterStage::setScene(int scene) noexcept
{
    if (scene < 0 || scene >= kScenes || scene == scene_)
        return;
    scene_ = scene;
    const auto m = static_cast<AssignMode>(mode_[static_cast<std::size_t>(scene)]);
    router_.setMode(m);
    phones_.setMode(m);
    phones_.setCue(availableCue(cue_[static_cast<std::size_t>(scene)], present_));
    for (int t = 0; t < kTracks; ++t)
        applyTrackAssign(t);
    bypassDirty_ = true;
}

void OutputRouterStage::setTopology(const AudioTopology& t) noexcept
{
    const auto portMask = static_cast<std::uint8_t>(t.outputs | bit(OutPort::Main));
    if (portMask != present_)
    {
        present_ = portMask;
        router_.setPresent(static_cast<std::uint8_t>(present_ & kPairMask));
        phones_.setCue(availableCue(cue_[static_cast<std::size_t>(scene_)], present_));
        xyEightChannel_ = 0;
        for (int p = 0; p < kRouterPairs; ++p)
            if ((present_ & (1u << p)) != 0)
                xyEightChannel_ |= static_cast<std::uint16_t>((1u << (p + 1)) | (3u << (2 * p + 5)));
        xyMasterPlus6_ = static_cast<std::uint16_t>((xyEightChannel_ & ~((1u << 1) | (3u << 5))) | 1u);
    }
    if (t.direct != directPresent_)
    {
        directPresent_ = t.direct;
        for (int tr = 0; tr < kTracks; ++tr) // direct tracks move to or from their OUT ASSIGN
            applyTrackAssign(tr);
    }
}

void OutputRouterStage::setOutputTrim(float index) noexcept
{
    trim_.setTarget(outputTrimGain(toIndex(index, 0, 1023)), 0);
}

void OutputRouterStage::monitor(BlockBuffers& b, Mixer& m) noexcept
{
    monitor_.process(b.inputL, b.inputR, buses_);
    m.setMonitorInput(buses_.inputL, buses_.inputR);
}

void OutputRouterStage::process(BlockBuffers& b, const Mixer& m, BusInsert* xy, int xyOutput,
                                std::uint16_t xyTracks, BusInsert* main12) noexcept
{
    const TrackOutputs tracks {b.track.data(), m.stripOutputMask(), xyTracks};
    const float* master[2] = {b.master.l, b.master.r};
    router_.process(tracks, master, outputs_, xy, xyOutput, main12);
    if (((present_ >> kPhonesBit) & 1u) == 0)
        return; // no headphone port: nothing to compute
    buses_.auxL = b.auxActive ? b.aux.l : nullptr;
    buses_.auxR = b.auxActive ? b.aux.r : nullptr;
    buses_.phonesL = b.phonesAuxActive ? b.phonesAux.l : nullptr;
    buses_.phonesR = b.phonesAuxActive ? b.phonesAux.r : nullptr;
    buses_.lineL = b.inputs[model::input::kInLineL];
    buses_.lineR = b.inputs[model::input::kInLineR];
    buses_.pads = {b.cueTap.data(), b.activeTracks & b.cueCapture};
    phones_.process(outputs_, master, buses_, phones_l_, phones_r_);
}

void OutputRouterStage::output(BlockBuffers& b) noexcept
{
    b.port.fill(nullptr); // FilterSend included (silent unless the analog-filter slot writes it after)
    bool silent = false;
    const float* mute = router_.muteAllGains(silent);
    const bool trimIdle = trim_.idle();
    const bool knobIdle = knob_.idle(), gateIdle = gate_.idle();
    if (! knobIdle)
        knob_.fill(knobGain_, kN);
    if (! gateIdle)
        gate_.fill(gateGain_, kN);
    if (stockResample_)
    {
        // Stock's internal bounce is a half-level copy of the selected OUT 1-2 pair, before the physical output.
        for (int c = 0; c < 2; ++c)
        {
            const float* src = outputs_.ch[static_cast<std::size_t>(c)];
            if (silent || src == nullptr || (gateIdle && gate_.current() == 0.0f))
                std::memset(stockTap_[c], 0, sizeof(stockTap_[c]));
            else
            {
                routing::copyScale(stockTap_[c], src, 0.5f, kN);
                if (! gateIdle)
                    routing::multiply(stockTap_[c], gateGain_, kN);
                if (mute != nullptr)
                    routing::multiply(stockTap_[c], mute, kN);
            }
        }
    }
    if (silent)
    {
        if (! trimIdle)
            trim_.fill(nullptr, kN);
        return;
    }
    // Every output: × trim (MIX-060 / MIX-023), then × mute-all — the research device stage's order (device_out.py:
    // OutputVolume, then BulkMute), so the result is bit-exact with it (two multiplies only during a mute-all fade).
    const float tv = trim_.current();
    const bool unity = trimIdle && tv == 1.0f && mute == nullptr;
    if (! trimIdle)
        trim_.fill(gain_, kN);
    const auto emit = [&](int port, const float* l, const float* r, float* dl, float* dr) noexcept {
        if (l == nullptr || r == nullptr || ((present_ >> port) & 1u) == 0)
            return;
        // The MAIN OUT pot's factor of this port (1 = none): a constant, or a ramp (knobGain_ / gateGain_).
        const bool main = port == 0;
        const float k = main ? gate_.current() : knob_.current();
        const float* ramp = main ? (gateIdle ? nullptr : gateGain_) : (knobIdle ? nullptr : knobGain_);
        const bool knobUnity = ramp == nullptr && k == 1.0f;
        if (unity && knobUnity)
        {
            b.port[static_cast<std::size_t>(2 * port)] = l;
            b.port[static_cast<std::size_t>(2 * port + 1)] = r;
            return;
        }
        if (trimIdle)
        {
            routing::copyScale(dl, l, tv, kN);
            routing::copyScale(dr, r, tv, kN);
        }
        else
        {
            routing::copyGain(dl, l, gain_, kN);
            routing::copyGain(dr, r, gain_, kN);
        }
        if (mute != nullptr)
        {
            routing::multiply(dl, mute, kN);
            routing::multiply(dr, mute, kN);
        }
        if (ramp != nullptr)
        {
            routing::multiply(dl, ramp, kN);
            routing::multiply(dr, ramp, kN);
        }
        else if (! knobUnity)
        {
            routing::copyScale(dl, dl, k, kN);
            routing::copyScale(dr, dr, k, kN);
        }
        b.port[static_cast<std::size_t>(2 * port)] = dl;
        b.port[static_cast<std::size_t>(2 * port + 1)] = dr;
    };
    for (int p = 0; p < kRouterPairs; ++p)
        emit(p, outputs_.ch[static_cast<std::size_t>(2 * p)], outputs_.ch[static_cast<std::size_t>(2 * p + 1)],
             port_[p][0], port_[p][1]);
    emit(kPhonesBit, phones_l_, phones_r_, port_[kRouterPairs][0], port_[kRouterPairs][1]);
    // The direct outputs: their device has its own level, so no trim and no MAIN pot; the mute-all fade applies.
    for (int c = 0; c < kDirectChannels; ++c)
    {
        const float* src = outputs_.direct[static_cast<std::size_t>(c)];
        if (src == nullptr)
            continue;
        if (mute != nullptr)
        {
            routing::copyGain(directPort_[c], src, mute, kN);
            src = directPort_[c];
        }
        b.port[static_cast<std::size_t>(kDirectFirst + c)] = src;
    }
}
void OutputRouterStage::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    if (scene < 0 || scene >= kScenes || a < 0 || a >= kTracks || b < 0 || b >= kTracks || a == b)
        return;
    const auto s = static_cast<std::size_t>(scene);
    std::swap(assign_[s][static_cast<std::size_t>(a)], assign_[s][static_cast<std::size_t>(b)]);
    std::swap(directAssign_[s][static_cast<std::size_t>(a)], directAssign_[s][static_cast<std::size_t>(b)]);
    thruBypass_[s] = exchangeBits(thruBypass_[s], a, b);
    if (live)
        router_.exchangeTracks(a, b);
}

} // namespace engine::mix
