// Steps 12–13 of the engine block (plan §5.1; ported from v1 engine/mixer/OutputRouterStage): the output router,
// the headphone cue, the input monitor and the output trim, as one plain member of engine::Engine (stages::
// OutputRouterStage). It also keeps the routing parameters of the 16 scenes (a scene switch is an index change).
//
//   before step 11  monitor(b, mixer)   InputMonitor → MonitorBuses::input and Mixer::setMonitorInput (master)
//   step 12         process(b, m)       OutputRouter (Main / OUT 3-4 / 5-6 / 7-8 from the master and the strips'
//                                       post-fader blocks, optional XY FX on a selected jack), then HeadphoneRouter
//                                       (cue + aux + monitor × level)
//   step 13         output(b)           output trim (MIX-060, every logical output incl. headphones, MIX-023) and the
//                                       mute-all fade → BlockBuffers::port. FilterSend keeps its existing semantics:
//                                       null (silent) unless the analog-filter slot writes b.port[FilterSend] after
//                                       this step.
//
// Parameters (set(); the engine maps these ids from the params catalogue):
//   routing.assignMode   scene      0 M + 6CH, 1 8CH (MIX-030)
//   routing.outAssign    track      0 "--", 1 OUT1-2 … 4 OUT7-8, 5 … 12 mono 1 … 8 (MIX-031)
//   routing.headphoneCue scene      0 MASTER, 1 OUT1-2 … 4 OUT7-8, 5 … 12 mono 1 … 8 (MIX-040)
//   routing.monitorLevel project    0–127, 100 = unity (MIX-050, UI-323)
//   routing.monitor      global     0/1 input monitor on (MIX-050; the sampler switches it)
//   routing.thruBypass   track      0/1 Thru BYPASS (MIX-051): Engine bypasses both inserts of the Thru track
// plus mixer.headphoneVolume and mixer.outputTrim (the mixer's ids), forwarded by Engine::applyMixerGlobal.
#pragma once

#include "base/Types.h"
#include "engine/Topology.h"
#include "engine/mix/HeadphoneRouter.h"
#include "engine/mix/InputMonitor.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/OutputRouter.h"
#include "engine/mix/Ramps.h"
#include "engine/BlockBuffers.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace engine::mix
{
enum class RoutingParam : std::uint8_t
{
    AssignMode,
    OutAssign,
    HeadphoneCue,
    MonitorLevel,
    Monitor,
    ThruBypass,
    MainKnob,
    DirectAssign, // the direct output (model::DirectOut index), per scene and track
    Count
};
inline constexpr std::string_view kRoutingParamIds[] = {
    "routing.assignMode", "routing.outAssign",  "routing.headphoneCue", "routing.monitorLevel",
    "routing.monitor",    "routing.thruBypass", "routing.mainKnob",     "routing.directAssign"};
static_assert(std::size(kRoutingParamIds) == static_cast<std::size_t>(RoutingParam::Count));

class OutputRouterStage
{
public:
    OutputRouterStage() noexcept;

    // ---- message thread ----
    void prepare(double sampleRate) noexcept;

    // ---- audio thread ----
    bool set(RoutingParam, base::Scope, float value) noexcept; // true = applied (a scene / track parameter needs its scope)
    void setScene(int scene) noexcept;              // the scene's mode, cue and assignments (block start)
    void setTopology(const AudioTopology&) noexcept; // the device's logical outputs (Main always)
    bool hasPhones() const noexcept { return (present_ & bit(OutPort::Phones)) != 0; } // a headphone port
    void setHeadphoneVolume(float index) noexcept { phones_.setLevel(index); }
    void setOutputTrim(float index1023) noexcept;
    std::uint32_t directTracks() const noexcept { return router_.directTracks(); }
    void setReferenceQuirk(bool on) noexcept // FX-052 reference profile: the F209 selector quirk (headphones, mode)
    {
        phones_.setReferenceQuirk(on);
        router_.setReferenceQuirk(on);
    }

    void monitor(BlockBuffers& b, Mixer& m) noexcept;                       // before step 11
    void process(BlockBuffers& b, const Mixer& m, BusInsert* xy = nullptr, int xyOutput = 0,
                 std::uint16_t xyTracks = 0, BusInsert* main12 = nullptr) noexcept; // step 12 (main12: OutputRouter)
    void output(BlockBuffers& b) noexcept;              // step 13

    // Thru BYPASS of the current scene (bit t), for the engine's FX bypass override.
    std::uint16_t thruBypassMask() const noexcept { return thruBypass_[static_cast<std::size_t>(scene_)]; }
    bool thruBypassChanged() noexcept
    {
        const bool c = bypassDirty_;
        bypassDirty_ = false;
        return c;
    }

    OutputRouter& router() noexcept { return router_; }
    const OutputRouter& router() const noexcept { return router_; }
    HeadphoneRouter& headphones() noexcept { return phones_; }
    InputMonitor& input() noexcept { return monitor_; }
    const OutputBuffers& outputs() const noexcept { return outputs_; }
    const float* phonesTap(int ch) const noexcept { return hasPhones() ? (ch == 0 ? phones_l_ : phones_r_) : nullptr; }
    void setStockPlayback(bool on) noexcept { stockResample_ = on; }
    const float* resampleTap(int ch) const noexcept
    {
        return stockResample_ ? stockTap_[ch & 1] : router_.resampleTap(ch);
    }
    int scene() const noexcept { return scene_; }
    std::uint16_t xyOutputs(AssignMode mode) const noexcept
    {
        return mode == AssignMode::MasterPlus6 ? xyMasterPlus6_ : xyEightChannel_;
    }
    // Track exchange (Engine::exchangeTracks): the scene's OUT ASSIGN and THRU BYPASS of tracks a and b, and, when
    // `live`, the router's selectors.
    void exchangeTracks(int scene, int a, int b, bool live) noexcept;

private:
    void applyTrackAssign(int track) noexcept;

    OutputRouter router_;
    HeadphoneRouter phones_;
    InputMonitor monitor_;

    // Per scene (16) / scene × track.
    std::array<std::uint8_t, kScenes> mode_ {};
    std::array<std::uint8_t, kScenes> cue_ {};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> assign_ {};
    std::array<std::array<std::uint8_t, kTracks>, kScenes> directAssign_{};
    std::uint8_t directPresent_ = 0; // bit n = direct output n + 1 is played
    std::array<std::uint16_t, kScenes> thruBypass_ {};
    int scene_ = 0;
    bool bypassDirty_ = true;
    std::uint8_t present_ = 1; // OutPort bits
    std::uint16_t xyMasterPlus6_ = 1, xyEightChannel_ = (1u << 1) | (3u << 5);

    MonitorBuses buses_ {};
    OutputBuffers outputs_ {};
    bool stockResample_ = false;
    alignas(16) float stockTap_[2][kBlockFrames] {};
    GainRamp trim_;
    // The MAIN OUT pot (routing.mainKnob): PHONES and OUT3-8 × the trim law of the pot, MAIN × 0/1 (F113). Unity at
    // the default 1023, so the device-stage goldens are unchanged.
    GainRamp knob_, gate_;
    alignas(16) float knobGain_[kBlockFrames] {};
    alignas(16) float gateGain_[kBlockFrames] {};
    alignas(16) float phones_l_[kBlockFrames] {};
    alignas(16) float phones_r_[kBlockFrames] {};
    alignas(16) float gain_[kBlockFrames] {};
    alignas(16) float port_[kRouterPairs + 1][2][kBlockFrames] {}; // trimmed Main … Out78, Phones
    alignas(16) float directPort_[kDirectChannels][kBlockFrames]{}; // direct outputs during a mute-all fade
};
} // namespace engine::mix
