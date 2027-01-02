// FxSlotBank — see FxSlotBank.h.
#include "engine/fx/FxSlotBank.h"

#include "engine/ExchangeBits.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"
#include "fx/effects/Plugin.h"

#include <bit>
#include <cmath>
#include <cstring>

namespace engine::fxbank
{
namespace
{
// Additional pages have no lock/glide/modulation overlay. The shell already
// remembers them per type, so keep the bank's second copy to one page.
constexpr int kK = base::kEffectPage;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f; // NaN → 0 (FX-057)
}
} // namespace

FxSlotBank::FxSlotBank()
{
    for (int i = 0; i < kFxSlots; ++i)
    {
        auto& o = owned_[static_cast<std::size_t>(i)];
        o = std::make_unique<::fx::FxProcessor>(); // rt-ok: message thread, construction
        const auto s = static_cast<std::size_t>(i);
        o->bindActivity(running_[s], current_[s], pending_[s]);
        o->bindReleases(released_);
        slots_[s].store(o.get(), std::memory_order_relaxed);
    }
    constexpr int buses[] {kSendSlot, kMasterSlot};
    for (int i = 0; i < base::kTracks + kBusHooks; ++i)
    {
        auto& h = hooks_[static_cast<std::size_t>(i)];
        h.bank = this;
        h.which = i < base::kTracks ? i : buses[i - base::kTracks];
    }
    ctx_.triggerOffset.fill(-1);
    eqInput_.allocate(2 * base::capture::CaptureRing::kMaxWrite); // optional display, never required for audio
}

FxSlotBank::~FxSlotBank() = default;

void FxSlotBank::Hook::process(float* l, float* r) noexcept
{
    if (which < base::kTracks)
        bank->processInsert(which, l, r);
    else if (which == kSendSlot)
    {
        if (! bank->processSend(l, r)) // idle between fillHooks and now: keep the contract (silence)
        {
            std::memset(l, 0, sizeof(float) * base::kBlockFrames);
            std::memset(r, 0, sizeof(float) * base::kBlockFrames);
        }
    }
    else
        bank->processMaster(l, r);
}

int FxSlotBank::fillHooks(mix::Hooks& h) noexcept
{
    int active = 0;
    static constexpr std::array<bool, kInsertSlots> off {};
    if (std::memcmp(running_.data(), off.data(), kInsertSlots * sizeof(bool)) == 0)
        h.insert.fill(nullptr);
    else
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            // The mixer needs one hook per rack. The stretch governor charges for every active slot.
            const int before = active;
            for (int unit = 0; unit < kInsertUnits; ++unit)
            {
                const int s = insertSlot(t, unit);
                if (running_[static_cast<std::size_t>(s)] && insertProcessesAudio(slot(s)))
                    ++active;
            }
            const auto i = static_cast<std::size_t>(t);
            h.insert[i] = active == before ? nullptr : &hooks_[i];
        }
    }
    h.sendFx = sendIdle() ? nullptr : &hooks_[base::kTracks];
    h.masterFx = masterIdle() ? nullptr : &hooks_[base::kTracks + 1];
    return active;
}

std::uint32_t FxSlotBank::claimTailTracks(BlockBuffers& b) noexcept
{
    std::uint32_t claimed = 0;
    for (int t = 0; t < base::kTracks; ++t)
    {
        if (((b.activeTracks >> t) & 1u) != 0)
            continue;
        if (insertRings(t))
        {
            b.track[static_cast<std::size_t>(t)].clear();
            claimed |= 1u << t;
        }
        else
            skipSilentInserts(t);
    }
    return claimed;
}

void FxSlotBank::build(const ::fx::EffectRegistry& registry, std::span<const std::string_view> enabledFlags,
                       ::fx::Instances instances)
{
    insertTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Insert, enabledFlags);
    analogControllerSlot_ = -1;
    analogControlType_ = ::fx::typeIndexOf(insertTypes_, "afsControl");
    sendTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Send, enabledFlags);
    masterTypes_ = ::fx::listFor(registry, ::fx::SlotKind::Master, enabledFlags);
    // The knobs whose lock ends glide back: continuous ones (more than 8 steps, no SYNC form). Message thread.
    insertGlide_.assign(insertTypes_.size(), 0); // rt-ok: message thread, build()
    for (std::size_t i = 0; i < insertTypes_.size(); ++i)
        if (const auto* set = insertTypes_[i] != nullptr ? ::fx::effectParams(insertTypes_[i]->id, ::fx::kSlotInsert)
                                                         : nullptr)
            for (const auto& def : set->params)
                if (def.k >= 0 && def.k < base::kKnobs && ! def.discrete &&
                    ! ::fx::hasSync(def.family) && def.free.span() > 8)
                    insertGlide_[i] = static_cast<std::uint8_t>(insertGlide_[i] | 1u << def.k);
    gliding_.fill(0);
    for (int k = 0; k < 3; ++k)
    {
        const auto list =
            types(k == 0 ? ::fx::SlotKind::Insert : (k == 1 ? ::fx::SlotKind::Send : ::fx::SlotKind::Master));
        auto& t = pluginType_[static_cast<std::size_t>(k)];
        t = -1;
        for (std::size_t i = 0; i < list.size() && t < 0; ++i)
            if (::fx::isPluginEffect(*list[i]))
                t = static_cast<std::int8_t>(i);
    }
    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto list = types(kindOf(s));
        slot(s).build(kindOf(s), list, instances);
        auto& st = state_[static_cast<std::size_t>(s)];
        st = SlotParams{};
        st.stored.assign(list.size() * kK, 0.0f); // rt-ok: message thread, build()
        attachPlugin(s);
    }
}

::fx::effects::Plugin* FxSlotBank::pluginEffect(int s) const noexcept
{
    const auto k = kindOf(s);
    const int t = pluginType_[k == ::fx::SlotKind::Insert ? 0u : (k == ::fx::SlotKind::Send ? 1u : 2u)];
    return t < 0 ? nullptr : static_cast<::fx::effects::Plugin*>(slot(s).effect(t)); // isPluginEffect: its class
}

void FxSlotBank::attachPlugin(int s) noexcept
{
    if (auto* p = pluginEffect(s); p != nullptr && p->node() != plugins_[static_cast<std::size_t>(s)])
        p->setNode(plugins_[static_cast<std::size_t>(s)]);
}

// One board serves all tracks. The lowest numbered enabled insert owns it, even during rests.
void FxSlotBank::selectAnalogController() noexcept
{
    analogControllerSlot_ = -1;
    if (analogControlType_ < 0)
        return;
    for (int s = 0; s < kInsertSlots; ++s)
    {
        const auto& p = slot(s);
        if (p.pending() == analogControlType_ && ! p.bypassed() && ! p.disabled())
        {
            analogControllerSlot_ = s;
            break;
        }
    }
}

AnalogFilterControls FxSlotBank::analogFilterControls() const noexcept
{
    if (analogControllerSlot_ < 0)
        return {};
    // The shell holds the stored value after step locks and LFO modulation.
    const auto& controller = *slot(analogControllerSlot_).shell(analogControlType_);
    return {.highpass = static_cast<int>(controller.param(0) * 1023.0f + 0.5f),
            .drive = static_cast<int>(controller.param(1) * 1023.0f + 0.5f),
            .active = controller.param(2) >= 0.5f,
            .slot = analogControllerSlot_};
}

void FxSlotBank::refreshHostedInserts(int track) noexcept
{
    const auto bit = 1u << track;
    hostedInserts_ &= ~bit;
    for (int u = 0; u < kInsertUnits; ++u)
        if (plugin(insertSlot(track, u)) != nullptr)
        {
            hostedInserts_ |= bit;
            return;
        }
}

void FxSlotBank::giveTracks(int s) noexcept
{
    if (auto* node = plugins_[static_cast<std::size_t>(s)])
        node->setTracks({feed_, trackOf(s) + 1});
}

void FxSlotBank::setPlugin(int s, ::fx::HostedEffect* node) noexcept
{
    if (! validSlot(s))
        return;
    auto& cell = plugins_[static_cast<std::size_t>(s)];
    ::fx::HostedEffect* old = cell;
    if (old == node)
        return;
    cell = node;
    if (s < kInsertSlots)
        refreshHostedInserts(s / kInsertUnits);
    giveTracks(s);
    attachPlugin(s);
    if (old != nullptr)
        old->drop(ctx_); // never run again here
}

void FxSlotBank::clearPlugins() noexcept
{
    hostedInserts_ = 0;
    for (int s = 0; s < kFxSlots; ++s)
    {
        plugins_[static_cast<std::size_t>(s)] = nullptr;
        if (auto* p = pluginEffect(s))
            p->setNode(nullptr);
    }
}

::fx::EffectBase* FxSlotBank::takeReleased() noexcept
{
    // The bridge asks in every block, and the slots are spread over as many cache lines.
    if (! released_.load(std::memory_order_relaxed))
        return nullptr;
    for (auto& o : owned_)
        if (o->hasReleased())
            return o->takeReleased();
    released_.store(false, std::memory_order_relaxed); // no slot runs now, so none can have released since
    return nullptr;
}

std::span<const ::fx::EffectDescriptor* const> FxSlotBank::types(::fx::SlotKind k) const noexcept
{
    return k == ::fx::SlotKind::Insert ? insertTypes_ : (k == ::fx::SlotKind::Send ? sendTypes_ : masterTypes_);
}

bool FxSlotBank::prepare(double sampleRate, int maxBlock)
{
    for (auto& o : owned_)
        if (! o->prepare(sampleRate, maxBlock))
            return false;
    setFxMode(mode_);
    dipSamples_ = dsp::muteFadeSamples(sampleRate);
    send_.setOrder(dipSamples_, send_.wanted);
    master_.setOrder(dipSamples_, master_.wanted);
    midiMask_ = 0;
    flashUntil_.fill(0);
    // Long enough to span multiple screen frames, with a dark interval between sixteenths at 120 BPM.
    flashBlocks_ = static_cast<std::uint64_t>(std::ceil(0.080 * sampleRate / base::kBlockFrames));
    analogControllerSlot_ = -1;
    if (metered_ >= 0)
        slot(metered_).setMetered(true);
    return true;
}

float FxSlotBank::stored(int s, int type, int k) const noexcept
{
    if (! validSlot(s) || type < 0 || k < 0 || k >= base::kEffectKnobs)
        return 0.0f;
    if (k >= kK)
    {
        const auto* shell = slot(s).shell(type);
        return shell ? shell->param(k) : 0.0f;
    }
    const auto& st = state_[static_cast<std::size_t>(s)];
    const auto i = static_cast<std::size_t>(type * kK + k);
    return i < st.stored.size() ? st.stored[i] : 0.0f;
}

float FxSlotBank::heard(const SlotParams& st, int type, int k) noexcept
{
    float v = st.effective[k];
    if (k < base::kKnobs && ((st.glideMask >> k) & 1u) != 0) // a lock's return glide: from glideFrom to effective
        v += (st.glideFrom[k] - v) * static_cast<float>(st.glideLeft[k]) / static_cast<float>(kGlideBlocks);
    if (k < base::kKnobs && ((st.modMask >> k) & 1u) != 0 && st.modType == type)
        v = clamp01(v + st.amount[k]); // FX-084
    return v;
}

void FxSlotBank::push(int s, int type, int k) noexcept
{
    slot(s).setParam(type, k, heard(state_[static_cast<std::size_t>(s)], type, k));
}

void FxSlotBank::stopGlides(int s) noexcept
{
    state_[static_cast<std::size_t>(s)].glideMask = 0;
    if (s < kInsertSlots)
        setGliding(s, false);
}

void FxSlotBank::endLocks(int s, int type, std::uint8_t ended) noexcept
{
    auto& st = state_[static_cast<std::size_t>(s)];
    const auto t = static_cast<std::size_t>(type);
    const std::uint8_t glides = t < insertGlide_.size() ? insertGlide_[t] : 0;
    for (; ended != 0; ended &= static_cast<std::uint8_t>(ended - 1))
    {
        const int k = std::countr_zero(ended);
        const auto bit = static_cast<std::uint8_t>(1u << k);
        const float target = st.stored[t * kK + static_cast<std::size_t>(k)];
        float now = st.effective[k]; // what the effect has now, before modulation
        if ((st.glideMask & bit) != 0)
            now += (st.glideFrom[k] - now) * static_cast<float>(st.glideLeft[k]) / static_cast<float>(kGlideBlocks);
        if (target == st.effective[k] && now == target)
            continue;
        if ((glides & bit) != 0 && now != target)
        {
            st.glideFrom[k] = now;
            st.glideLeft[k] = static_cast<std::uint8_t>(kGlideBlocks);
            st.glideMask = static_cast<std::uint8_t>(st.glideMask | bit);
            setGliding(s, true);
        }
        else
            st.glideMask = static_cast<std::uint8_t>(st.glideMask & ~bit);
        st.effective[k] = target;
        push(s, type, k);
    }
}

void FxSlotBank::tickGlides() noexcept
{
    for (std::size_t word = 0; word < gliding_.size(); ++word)
    for (auto left = gliding_[word]; left != 0; left &= left - 1)
    {
        const int s = static_cast<int>(word * kGlideWordBits) + std::countr_zero(left);
        auto& st = state_[static_cast<std::size_t>(s)];
        const int t = slot(s).pending();
        if (t < 0)
        {
            stopGlides(s);
            continue;
        }
        for (auto m = st.glideMask; m != 0; m &= static_cast<std::uint8_t>(m - 1))
        {
            const int k = std::countr_zero(m);
            if (--st.glideLeft[k] == 0)
                st.glideMask = static_cast<std::uint8_t>(st.glideMask & ~(1u << k));
            push(s, t, k);
        }
        if (st.glideMask == 0)
            setGliding(s, false);
    }
}

void FxSlotBank::retype(int s, int type) noexcept
{
    auto& st = state_[static_cast<std::size_t>(s)];
    st.lockMask = 0;
    st.latchMask = 0;
    st.ringMask = 0; // the processor drops the spare and fades the tail out (FxProcessor::requestType)
    stopGlides(s);
    if (type < 0)
        return;
    for (int k = 0; k < kK; ++k)
    {
        st.effective[k] = st.stored[static_cast<std::size_t>(type * kK + k)];
        push(s, type, k);
    }
    if (const auto* shell = slot(s).shell(type))
        for (int k = kK; k < shell->paramCount(); ++k)
            st.effective[k] = shell->param(k);
}

void FxSlotBank::setType(int s, int type) noexcept
{
    if (! validSlot(s))
        return;
    auto& proc = slot(s);
    const int before = proc.pending();
    proc.requestType(type);
    if (proc.pending() != before)
    {
        retype(s, proc.pending());
        if (s < kInsertSlots && (before == analogControlType_ || proc.pending() == analogControlType_))
            selectAnalogController();
    }
}

void FxSlotBank::setBypass(int s, bool on) noexcept
{
    if (! validSlot(s) || slot(s).bypassed() == on)
        return;
    slot(s).setBypass(on);
    if (s < kInsertSlots && analogControlType_ >= 0 && slot(s).pending() == analogControlType_)
        selectAnalogController();
}

void FxSlotBank::setKnob(int s, int type, int k, float v01) noexcept
{
    if (! validSlot(s) || type < 0 || type >= slot(s).typeCount() || k < 0 || k >= base::kEffectKnobs)
        return;
    auto& proc = slot(s);
    auto& st = state_[static_cast<std::size_t>(s)];
    const float v = clamp01(v01);
    if (k < kK)
        st.stored[static_cast<std::size_t>(type * kK + k)] = v;
    if (type != proc.pending())
        proc.setParam(type, k, v);           // the type's own instance keeps its last value (FX-006)
    else if (k >= base::kKnobs || ((st.lockMask >> k) & 1u) == 0) // FX-081: an edit during a lock changes only the stored value
    {
        st.effective[k] = v;
        push(s, type, k);
    }
}

void FxSlotBank::setOption(int s, int type, int which, int v) noexcept
{
    if (validSlot(s))
        slot(s).setOption(type, which, v);
}

void FxSlotBank::applyScene(const FxSlotState& scene) noexcept
{
    insertOrder_ = scene.insertOrder;
    send_.setOrder(dipSamples_, base::inOrder(base::kSendFxSlots, scene.sendOrder));
    master_.setOrder(dipSamples_, base::inOrder(base::kMasterFxSlots, scene.masterOrder));
    for (int s = 0; s < kFxSlots; ++s)
    {
        const auto& in = scene.slot[static_cast<std::size_t>(s)];
        auto& proc = slot(s);
        auto& st = state_[static_cast<std::size_t>(s)];
        proc.requestType(in.type);
        proc.setBypass(in.bypass != 0);
        const int t = proc.pending();
        if (t < 0)
        {
            st.lockMask = st.latchMask = st.ringMask = 0;
            stopGlides(s);
            continue;
        }
        for (int k = 0; k < kK; ++k)
            st.stored[static_cast<std::size_t>(t * kK + k)] = clamp01(in.params[k]);
        if (auto* shell = proc.shell(t))
            for (int k = kK; k < shell->paramCount(); ++k)
                shell->setParam(k, in.params[k]);
        for (int i = 0; i < kSlotOptions; ++i)
            if (((in.optionMask >> i) & 1u) != 0)
                proc.setOption(t, i, in.options[i]);
        retype(s, t);
    }
    selectAnalogController();
    setFxMode(::fx::fxModeFromValue(scene.fxMode));
    setQuirkProfile(scene.quirkMask);
}

void FxSlotBank::applyStepLocks(int track, const FxStepLocks& locks) noexcept
{
    if (track < 0 || track >= base::kTracks)
        return;
    for (int u = 0; u < kInsertUnits; ++u)
    {
        const int s = insertSlot(track, u);
        const int t = pendingType(s);
        if (t < 0)
            continue; // an empty slot plays no lock, and a new type starts without any (setType, applyScene)
        auto& st = state_[static_cast<std::size_t>(s)];
        const bool same = locks.type[u] == t; // FX-080
        const std::uint8_t mask = same ? locks.mask[u] : 0;
        const auto hold = static_cast<std::uint8_t>(same ? locks.hold[u] & mask : 0);
        const auto ring = static_cast<std::uint8_t>(same && ringable(t) ? locks.ring[u] & mask & ~hold : 0);
        const auto latched = static_cast<std::uint8_t>(st.latchMask & ~mask); // earlier LATCH locks not locked again
        // RING: when a RING lock ends, the running instance rings on as the tail with every value it has (the locks
        // of this step reach the instance that takes over); those knobs jump to the stored value on the live path.
        // No spare: they end as STEP below. A RING lock that plays fades out a tail of an earlier throw.
        auto& proc = slot(s);
        const bool tailBefore = proc.ringing();
        if (const auto ringEnds = static_cast<std::uint8_t>(st.ringMask & ~mask); ringEnds != 0 && proc.ringOut())
            for (auto m = ringEnds; m != 0; m &= static_cast<std::uint8_t>(m - 1))
            {
                const int k = std::countr_zero(m);
                st.glideMask = static_cast<std::uint8_t>(st.glideMask & ~(1u << k));
                st.effective[k] = st.stored[static_cast<std::size_t>(t * kK + k)];
                push(s, t, k);
            }
        if (ring != 0)
        {
            proc.requestSpare();
            if (tailBefore)
                proc.killTail();
        }
        st.ringMask = ring;
        std::uint8_t ended = 0;
        for (int k = 0; k < base::kKnobs; ++k)
        {
            const auto bit = static_cast<std::uint8_t>(1u << k);
            if ((mask & bit) == 0)
            {
                if ((latched & bit) == 0 && st.effective[k] != st.stored[static_cast<std::size_t>(t * kK + k)])
                    ended = static_cast<std::uint8_t>(ended | bit);
                continue;
            }
            const float v = clamp01(locks.value[u][k]);
            const bool gliding = (st.glideMask & bit) != 0;
            st.glideMask = static_cast<std::uint8_t>(st.glideMask & ~bit); // a new lock jumps
            if (v != st.effective[k] || gliding)
            {
                st.effective[k] = v;
                push(s, t, k);
            }
        }
        st.latchMask = static_cast<std::uint8_t>(latched | hold);
        st.lockMask = static_cast<std::uint8_t>(mask | st.latchMask);
        endLocks(s, t, ended); // STEP locks of earlier steps (FX-079), gliding back
    }
}

void FxSlotBank::releaseLatches() noexcept
{
    for (int s = 0; s < kInsertSlots; ++s)
    {
        auto& st = state_[static_cast<std::size_t>(s)];
        const std::uint8_t ended = st.latchMask;
        if (ended == 0)
            continue;
        st.latchMask = 0;
        st.lockMask = static_cast<std::uint8_t>(st.lockMask & ~ended);
        if (const int t = slot(s).pending(); t >= 0)
            endLocks(s, t, ended);
    }
}

void FxSlotBank::setModulation(int track, int unit, int type, int k, float amount) noexcept
{
    if (track < 0 || track >= base::kTracks || unit < 0 || unit >= kInsertUnits || k < 0 || k >= base::kKnobs)
        return;
    const int s = insertSlot(track, unit);
    auto& st = state_[static_cast<std::size_t>(s)];
    if (st.modType != type) // the destination moved to another type: the old one's values return unmodulated
    {
        const std::uint8_t old = st.modMask;
        const int oldType = st.modType;
        st.modMask = 0;
        st.modType = static_cast<std::int8_t>(type);
        if (oldType >= 0 && oldType == slot(s).pending())
            for (int j = 0; j < base::kKnobs; ++j)
                if (((old >> j) & 1u) != 0)
                    push(s, oldType, j);
    }
    const auto bit = static_cast<std::uint8_t>(1u << k);
    const bool was = (st.modMask & bit) != 0;
    if (amount == 0.0f)
        st.modMask = static_cast<std::uint8_t>(st.modMask & ~bit);
    else
        st.modMask = static_cast<std::uint8_t>(st.modMask | bit);
    st.amount[k] = amount;
    if (type == slot(s).pending() && (was || amount != 0.0f))
        push(s, type, k); // FX-085: another type's destination does nothing
}

void FxSlotBank::setFxMode(::fx::FxMode m) noexcept
{
    mode_ = m;
    const auto f = ::fx::flagsFor(mode_);
    for (const auto address : base::kSendFxSlots)
        slot(busSlot(address)).setDisabled(f.sendDisabled);
    for (const auto address : base::kMasterFxSlots)
        slot(busSlot(address)).setDisabled(f.masterDisabled);
}

void FxSlotBank::setQuirkProfile(std::uint32_t mask) noexcept
{
    for (auto& o : owned_)
        o->setQuirkProfile(mask);
}

void FxSlotBank::exchangeInserts(int a, int b) noexcept
{
    if (a < 0 || a >= base::kTracks || b < 0 || b >= base::kTracks || a == b)
        return;
    if (metered_ >= 0)
        slot(metered_).setMetered(false);
    for (int u = 0; u < kInsertUnits; ++u)
    {
        const auto sa = static_cast<std::size_t>(insertSlot(a, u)), sb = static_cast<std::size_t>(insertSlot(b, u));
        auto* pa = slots_[sa].load(std::memory_order_relaxed);
        auto* pb = slots_[sb].load(std::memory_order_relaxed);
        pb->bindActivity(running_[sa], current_[sa], pending_[sa]);
        pa->bindActivity(running_[sb], current_[sb], pending_[sb]);
        slots_[sa].store(pb, std::memory_order_relaxed);
        slots_[sb].store(pa, std::memory_order_relaxed);
        std::swap(state_[sa], state_[sb]); // the vectors swap their buffers: nothing is allocated
        const bool ga = isGliding(static_cast<int>(sa)), gb = isGliding(static_cast<int>(sb));
        setGliding(static_cast<int>(sa), gb);
        setGliding(static_cast<int>(sb), ga);
        std::swap(plugins_[sa], plugins_[sb]); // a PLUGIN insert's hosted effect stays with its processor's Plugin
        giveTracks(static_cast<int>(sa));
        giveTracks(static_cast<int>(sb));
    }
    midiMask_ = exchangeBits(midiMask_, a, b); // the suspension follows its processors
    refreshHostedInserts(a);
    refreshHostedInserts(b);
    std::swap(insertOrder_[static_cast<std::size_t>(a)], insertOrder_[static_cast<std::size_t>(b)]);
    selectAnalogController();
    if (metered_ >= 0)
        slot(metered_).setMetered(true);
}

void FxSlotBank::setMeteredSlot(int s) noexcept
{
    if (metered_ >= 0)
        slot(metered_).setMetered(false);
    metered_ = validSlot(s) ? s : -1;
    if (metered_ >= 0)
        slot(metered_).setMetered(true);
}

void FxSlotBank::onTransportStart() noexcept
{
    if (! restartLfos_)
        return;
    for (auto& o : owned_)
        o->retrigger();
}

void FxSlotBank::silenceAndClear() noexcept
{
    for (auto& o : owned_)
        o->silenceAndClear();
}

void FxSlotBank::changeMidiTracks(std::uint16_t mask) noexcept
{
    for (unsigned changed = mask ^ midiMask_; changed; changed &= changed - 1)
    {
        const int t = std::countr_zero(changed);
        const bool off = ((mask >> t) & 1u) != 0;
        for (int u = 0; u < kInsertUnits; ++u)
        {
            const int s = insertSlot(t, u);
            slot(s).setInsertSuspended(off);
            // Stop CLAP processing and its delay lines, keeping the instance installed for the next input.
            if (auto* node = plugin(s); off && node != nullptr)
                node->drop(ctx_);
        }
    }
    midiMask_ = mask;
    selectAnalogController();
}

const ::fx::ProcessContext& FxSlotBank::beginBlock(const ::fx::ProcessContext& ctx, bool startedThisBlock) noexcept
{
    ++blockIndex_;
    // A display frame spans many blocks. Hold only the SOURCE lamp, never the DSP trigger or its offset.
    const auto hits = ctx.triggerMask & ((1u << base::kTracks) - 1u);
    for (std::uint32_t m = hits; m != 0; m &= m - 1)
        flashUntil_[static_cast<std::size_t>(std::countr_zero(m))] = blockIndex_ + flashBlocks_;
    tickGlides();
    setMidiTracks(ctx.midiTrackMask);
    if (startedThisBlock)
        onTransportStart();
    ctx_ = ctx;
    ctx_.blockIndex = blockIndex_ - 1;
    ctx_.transportStarted = startedThisBlock;
    return ctx_;
}

void FxSlotBank::publish(FxMeterFeed& f) noexcept
{
    f.blockIndex = blockIndex_;
    f.meteredSlot = static_cast<std::int8_t>(metered_);
    f.triggerFlash = 0;
    for (std::size_t t = 0; t < flashUntil_.size(); ++t)
        if (blockIndex_ < flashUntil_[t])
            f.triggerFlash |= 1u << t;
    f.current = current_;
    f.running = running_;
    f.dynamicEq = {};
    if (metered_ >= 0)
    {
        auto& p = slot(metered_);
        const auto m = p.takeMeters();
        const auto* d = p.descriptor(p.current());
        if (d && d->id == "dynamiceq")
            for (std::size_t i = 0; i < f.dynamicEq.size(); ++i)
                f.dynamicEq[i] = p.telemetry(static_cast<int>(i));
        for (int c = 0; c < 2; ++c)
        {
            f.inPeak[c] = m.in[c];
            f.outPeak[c] = m.out[c];
            f.telemetry[c] = m.telemetry[c];
        }
    }
    else
        f.inPeak[0] = f.inPeak[1] = f.outPeak[0] = f.outPeak[1] = f.telemetry[0] = f.telemetry[1] = 0.0f;
}
void FxSlotBank::publishInserts(int track, FxInsertLive& f) const noexcept
{
    if (track < 0 || track >= base::kTracks)
    {
        f = {};
        return;
    }
    f.track = static_cast<std::int8_t>(track);
    for (int u = 0; u < kInsertUnits; ++u)
    {
        const int s = insertSlot(track, u);
        const int type = slot(s).pending();
        const auto& st = state_[static_cast<std::size_t>(s)];
        const auto unit = static_cast<std::size_t>(u);
        f.type[unit] = static_cast<std::int8_t>(type);
        f.moved[unit] = 0;
        for (int k = 0; k < base::kKnobs; ++k)
        {
            const float v = type >= 0 ? heard(st, type, k) : st.effective[k]; // what push() gives the effect
            f.value[unit][static_cast<std::size_t>(k)] = v;
            if (type >= 0 && std::fabs(v - stored(s, type, k)) > 1.0e-4f)
                f.moved[unit] = static_cast<std::uint8_t>(f.moved[unit] | 1u << k);
        }
    }
}
} // namespace engine::fxbank
