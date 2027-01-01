// Instance: creation, the main-thread lifecycle, parameters, state and the restart sequence (InstanceProcess.cpp
// holds the audio side).
#include "plugin/clap/Instance.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/HostImpl.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/lv2/Adapter.h"
#include "plugin/lv2/Metadata.h"

#include <clap/ext/audio-ports.h>
#include <clap/ext/latency.h>
#include <clap/ext/note-name.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/ext/preset-load.h>
#include <clap/factory/preset-discovery.h>
#include <clap/ext/render.h>
#include <clap/ext/state.h>
#include <clap/ext/tail.h>
#include <clap/ext/timer-support.h>
#include <clap/plugin-features.h>
#include <sixteen/audio-input.h>
#include <sixteen/track-input.h>
#include <sixteen/transpose.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace plugin::clap
{
namespace
{
constexpr const char* kTag = "clap";
constexpr std::uint32_t kMaxPortChannels = 32;

bool hasFeature(const clap_plugin_descriptor_t& d, const char* f) noexcept
{
    for (auto p = d.features; p != nullptr && *p != nullptr; ++p)
        if (std::strcmp(*p, f) == 0)
            return true;
    return false;
}

std::string str(const char* s) { return s != nullptr ? s : ""; }
} // namespace

bool ParamInfo::stepped() const noexcept { return (flags & CLAP_PARAM_IS_STEPPED) != 0; }
bool ParamInfo::readOnly() const noexcept { return (flags & CLAP_PARAM_IS_READONLY) != 0; }
bool ParamInfo::hidden() const noexcept { return (flags & CLAP_PARAM_IS_HIDDEN) != 0; }
bool ParamInfo::assignable() const noexcept
{
    return ! hidden() && ! readOnly() && std::isfinite(minValue) && std::isfinite(maxValue) && maxValue > minValue;
}

base::Result<std::unique_ptr<Instance>> Instance::create(DsoRegistry& registry, const std::string& path,
                                                         const std::string& pluginId, Role role, const HostInfo& host)
{
    std::unique_ptr<Instance> inst(new Instance());
    inst->registry_ = &registry;
    inst->role_ = role;
    inst->hostInfo_ = host;
    inst->mainToken_ = base::rt::threadToken();
    inst->queuedValues_.reserve(2 * inst->toAudio_.capacity()); // the queue plus one block's worth being processed
    inst->gestures_.reserve(inst->toAudio_.capacity());
    initHost(inst->host_, *inst, inst->hostInfo_);

    const clap_plugin_descriptor_t* desc = nullptr;
    if (pluginId.starts_with(lv2::kIdPrefix))
    {
        auto made = lv2::create(path, pluginId, inst->host_);
        if (! made)
            return made.error();
        inst->plugin_ = made.value().plugin;
        inst->receivesTransport_ = made.value().receivesTransport;
        inst->lv2Description_ = made.value().description;
        desc = inst->plugin_->desc;
    }
    else
    {
        auto dso = registry.acquire(path);
        if (! dso)
            return dso.error();
        inst->dso_ = dso.value();
        const auto* factory = inst->dso_->pluginFactory();
        registry.withFactoryLock([&] {
            const std::uint32_t n = factory->get_plugin_count(factory);
            for (std::uint32_t k = 0; k < n && desc == nullptr; ++k)
            {
                const auto* d = factory->get_plugin_descriptor(factory, k);
                if (d != nullptr && d->id != nullptr && (pluginId.empty() || pluginId == d->id))
                    desc = d;
            }
            if (desc != nullptr && clap_version_is_compatible(desc->clap_version))
                inst->plugin_ = factory->create_plugin(factory, &inst->host_, desc->id);
        });
    }
    if (desc == nullptr)
        return base::Result<std::unique_ptr<Instance>>::failure("The plug-in is not in this file", pluginId + " in " + path);
    auto& info = inst->info_;
    info.id = str(desc->id);
    info.name = desc->name != nullptr && desc->name[0] != '\0' ? desc->name : info.id;
    info.vendor = str(desc->vendor);
    info.version = str(desc->version);
    info.description = str(desc->description);
    info.path = path;
    for (auto p = desc->features; p != nullptr && *p != nullptr; ++p)
        info.features.emplace_back(*p);
    info.effect = hasFeature(*desc, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT);
    info.instrument = hasFeature(*desc, CLAP_PLUGIN_FEATURE_INSTRUMENT) || ! info.effect;
    if (inst->plugin_ == nullptr)
        return base::Result<std::unique_ptr<Instance>>::failure("The plug-in could not be created", info.id);
    if (inst->plugin_->init == nullptr || ! inst->plugin_->init(inst->plugin_))
        return base::Result<std::unique_ptr<Instance>>::failure("The plug-in failed to start", info.id);
    inst->inited_ = true;
    inst->queryExtensions();
    if (role == Role::Effect && ! info.effect)
        return base::Result<std::unique_ptr<Instance>>::failure("Not an audio effect", info.id);
    inst->queryNotePorts();
    if (auto ports = inst->queryPorts(); ! ports)
        return ports.error();
    if (role == Role::Instrument && inst->dialect_ == NoteDialect::None && info.instrument && inst->notePortsExt_ != nullptr)
        APP_LOG_INFO(kTag, "%s has no note input: it plays without notes", info.id.c_str());
    inst->refreshParams();
    inst->readNoteNames();
    return inst;
}

void describeProcessTiming(const base::rt::TimingHistogram& t, char* out, std::size_t size) noexcept
{
    if (size == 0)
        return;
    std::snprintf(out, size, "n=%llu p99_us=%llu p999_us=%llu max_us=%llu", static_cast<unsigned long long>(t.count()),
                  static_cast<unsigned long long>(t.percentileUs(990)),
                  static_cast<unsigned long long>(t.percentileUs(999)), static_cast<unsigned long long>(t.maxUs()));
}

bool Instance::waitForAudioQuiesce() noexcept
{
    constexpr std::int64_t kMaxQuiesceNs = 500'000'000; // 500 ms hard upper bound against a wedged audio call
    constexpr int kMaxSpins = 5000;
    const std::int64_t deadline = base::os::monotonicNs() + kMaxQuiesceNs;
    for (int spins = 0; inAudioCall_.load(std::memory_order_seq_cst) != 0; ++spins)
    {
        if (spins >= kMaxSpins || base::os::monotonicNs() >= deadline)
        {
            APP_LOG_ERROR(kTag, "%s: audio call did not quiesce within 500 ms", info_.id.c_str());
            return false;
        }
        base::os::sleepForNs(100000);
    }
    return true;
}

Instance::~Instance()
{
    if (plugin_ == nullptr)
        return;
    checkMain("destroy");
    if (const auto& t = processTiming_; t.count() != 0)
    {
        char fields[128];
        describeProcessTiming(t, fields, sizeof fields);
        APP_LOG_INFO("dsp", "plugin process %s (%s%s): %s", info_.id.c_str(),
                     role_ == Role::Effect ? "effect" : "instrument", renderOffline_ ? ", offline" : "", fields);
    }
    // Atomic Detached handshake: prevent new audio calls from entering and wait a bounded time for in-flight calls.
    audio_.store(Detached, std::memory_order_seq_cst);
    const bool quiesced = waitForAudioQuiesce();
    if (quiesced)
    {
        pruneRetiredSnapshots();
        // The engine retired this instance: the audio thread is done with it. A plug-in still processing (installed in
        // an engine that was torn down) is stopped here, the only place left to do it: this thread is its audio thread
        // for that last call, so the plug-in's thread-check agrees.
        if (processing_.load(std::memory_order_acquire) && plugin_->stop_processing != nullptr)
        {
            audioToken_.store(base::rt::threadToken(), std::memory_order_release);
            plugin_->stop_processing(plugin_);
        }
        processing_.store(false, std::memory_order_release);
        if (activated_ && plugin_->deactivate != nullptr)
            plugin_->deactivate(plugin_);
        if (plugin_->destroy != nullptr)
        {
            if (dso_ != nullptr)
                registry_->withFactoryLock([&] { plugin_->destroy(plugin_); });
            else
                plugin_->destroy(plugin_);
        }
    }
    plugin_ = nullptr;
}

void Instance::checkMain(const char* what) const noexcept
{
    if (! onMainThread())
    {
        hostViolations_.fetch_add(1, std::memory_order_relaxed);
        APP_LOG_ERROR(kTag, "host called %s of %s off the main thread", what, info_.id.c_str());
    }
}

void Instance::checkAudio(const char* what) const noexcept
{
    if (! onAudioThread())
    {
        hostViolations_.fetch_add(1, std::memory_order_relaxed);
        APP_RTLOG(kTag, "host called %s off the audio thread", what);
    }
}

bool Instance::onMainThread() const noexcept { return base::rt::threadToken() == mainToken_; }

const void* Instance::library() const noexcept
{
    return dso_ != nullptr ? static_cast<const void*>(&dso_->entry()) : nullptr;
}

bool Instance::onAudioThread() const noexcept
{
    // The thread that started processing, or any real-time thread (the fork-join helper). An offline render may run
    // main and audio on one worker thread: it marks the processing part real-time.
    return base::rt::threadToken() == audioToken_.load(std::memory_order_acquire) || base::rt::isRealtimeThread();
}

Lifecycle Instance::lifecycle() const noexcept
{
    if (processing_.load(std::memory_order_acquire))
        return Lifecycle::Processing;
    if (activated_)
        return Lifecycle::Activated;
    return inited_ ? Lifecycle::Inited : Lifecycle::Created;
}

const void* Instance::extension(const char* id) const noexcept
{
    return plugin_ != nullptr && plugin_->get_extension != nullptr ? plugin_->get_extension(plugin_, id) : nullptr;
}

void Instance::queryExtensions()
{
    paramsExt_ = static_cast<const clap_plugin_params_t*>(extension(CLAP_EXT_PARAMS));
    stateExt_ = static_cast<const clap_plugin_state_t*>(extension(CLAP_EXT_STATE));
    portsExt_ = static_cast<const clap_plugin_audio_ports_t*>(extension(CLAP_EXT_AUDIO_PORTS));
    notePortsExt_ = static_cast<const clap_plugin_note_ports_t*>(extension(CLAP_EXT_NOTE_PORTS));
    latencyExt_ = static_cast<const clap_plugin_latency_t*>(extension(CLAP_EXT_LATENCY));
    tailExt_ = static_cast<const clap_plugin_tail_t*>(extension(CLAP_EXT_TAIL));
    timerExt_ = static_cast<const clap_plugin_timer_support_t*>(extension(CLAP_EXT_TIMER_SUPPORT));
    renderExt_ = static_cast<const clap_plugin_render_t*>(extension(CLAP_EXT_RENDER));
    if (paramsExt_ != nullptr && (paramsExt_->count == nullptr || paramsExt_->get_info == nullptr))
        paramsExt_ = nullptr;
    if (stateExt_ != nullptr && (stateExt_->save == nullptr || stateExt_->load == nullptr))
        stateExt_ = nullptr;
    if (portsExt_ != nullptr && (portsExt_->count == nullptr || portsExt_->get == nullptr))
        portsExt_ = nullptr;
    if (notePortsExt_ != nullptr && (notePortsExt_->count == nullptr || notePortsExt_->get == nullptr))
        notePortsExt_ = nullptr;
    // A track has a TRANSPOSE for its instrument only. One that does not hold to the contract gets transposed keys.
    const auto* transpose = role_ == Role::Instrument
                                ? static_cast<const sixteen_plugin_transpose_t*>(extension(SIXTEEN_EXT_TRANSPOSE))
                                : nullptr;
    if (transpose != nullptr && (transpose->struct_size < sizeof(*transpose) ||
                                 transpose->version != SIXTEEN_TRANSPOSE_VERSION || transpose->set_transpose == nullptr))
        transpose = nullptr;
    transposeExt_.store(transpose, std::memory_order_release);
    const auto* tracks = static_cast<const sixteen_plugin_track_input_t*>(extension(SIXTEEN_EXT_TRACK_INPUT));
    if (tracks != nullptr && (tracks->struct_size < sizeof(*tracks) || tracks->version != SIXTEEN_TRACK_INPUT_VERSION ||
                              tracks->set_tracks == nullptr || tracks->wanted == nullptr))
        tracks = nullptr;
    trackExt_.store(tracks, std::memory_order_release);
}

base::Result<void> Instance::queryPorts()
{
    checkMain("audio_ports");
    PortLayout p;
    // A valid extension can be told to disconnect, including after a restart
    // that removes a port. A legacy audio port fallback never opts into live input.
    const auto* inputExt = static_cast<const sixteen_plugin_audio_input_t*>(extension(SIXTEEN_EXT_AUDIO_INPUT));
    const bool optedIn = inputExt && inputExt->struct_size >= sizeof(*inputExt) &&
                         inputExt->version == SIXTEEN_AUDIO_INPUT_VERSION && inputExt->set_source;
    if (portsExt_ == nullptr)
    {
        // No port metadata: a stereo output, and (as PR #16 did for old instruments) a silent stereo input.
        p.inputs = {2};
        p.outputs = {2};
        p.mainIn = role_ == Role::Effect ? 0 : -1;
        p.declaredIn = 0;
        p.inChannels = role_ == Role::Effect ? 2 : 0;
        if (optedIn)
            inputExt->set_source(plugin_, SIXTEEN_INPUT_NONE);
        ports_ = p;
        return {};
    }
    for (int dir = 0; dir < 2; ++dir)
    {
        const bool input = dir == 0;
        const std::uint32_t n = portsExt_->count(plugin_, input);
        auto& list = input ? p.inputs : p.outputs;
        int& main = input ? p.mainIn : p.mainOut;
        main = -1;
        for (std::uint32_t k = 0; k < n; ++k)
        {
            clap_audio_port_info_t info {};
            if (! portsExt_->get(plugin_, k, input, &info) || info.channel_count > kMaxPortChannels)
                return base::Result<void>::failure("The plug-in's audio ports cannot be used", info_.id);
            list.push_back(info.channel_count);
            if (main < 0 && (info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0)
                main = static_cast<int>(k);
        }
        if (main < 0 && n > 0)
            main = 0;
    }
    const auto chans = [](const std::vector<std::uint32_t>& l, int i) {
        return i >= 0 ? l[static_cast<std::size_t>(i)] : 0u;
    };
    p.outChannels = chans(p.outputs, p.mainOut);
    p.inChannels = chans(p.inputs, p.mainIn);
    p.declaredIn = p.mainIn;
    const bool liveInput = optedIn && notePortsExt_ && dialect_ != NoteDialect::None &&
                           p.inChannels >= 1 && p.inChannels <= 2;
    if (role_ == Role::Instrument && ! liveInput)
    {
        p.mainIn = -1;
        p.inChannels = 0;
    }
    const bool noteOnly = role_ == Role::Instrument && generatesNotes_ && p.outputs.empty();
    if (!noteOnly && (p.outChannels < 1 || p.outChannels > 2))
        return base::Result<void>::failure("The plug-in needs a mono or stereo main output", info_.id);
    if (role_ == Role::Effect && (p.inChannels < 1 || p.inChannels > 2))
        return base::Result<void>::failure("The effect needs a mono or stereo main input", info_.id);
    if (optedIn)
    {
        const auto route = role_ == Role::Effect ? SIXTEEN_INPUT_TRACK
                                                : liveInput ? SIXTEEN_INPUT_EXTERNAL : SIXTEEN_INPUT_NONE;
        inputExt->set_source(plugin_, route);
    }
    ports_ = p;
    return {};
}

void Instance::readNoteNames()
{
    checkMain("note_name");
    if (role_ != Role::Instrument)
        return;
    const auto* ext = static_cast<const clap_plugin_note_name_t*>(extension(CLAP_EXT_NOTE_NAME));
    std::vector<NoteName> names;
    if (ext != nullptr && ext->count != nullptr && ext->get != nullptr)
    {
        constexpr std::uint32_t kMost = 1024; // a name for each key of a few ports and channels
        const std::uint32_t n = std::min(ext->count(plugin_), kMost);
        for (std::uint32_t k = 0; k < n; ++k)
        {
            clap_note_name_t name {};
            if (! ext->get(plugin_, k, &name) || name.key < 0 || name.key > 127)
                continue;
            names.push_back({name.key, std::string(name.name, std::find(name.name, name.name + CLAP_NAME_SIZE, '\0'))});
        }
    }
    noteNames_ = std::move(names);
    ++noteNamesSerial_;
}

void Instance::queryNotePorts()
{
    checkMain("note_ports");
    generatesNotes_ = false;
    dialect_ = NoteDialect::None;
    midiToo_ = false;
    notePort_ = 0;
    if (notePortsExt_ == nullptr)
    {
        // No note-ports extension: an instrument still gets CLAP note events (PR #16 sent them regardless).
        if (role_ == Role::Instrument)
            dialect_ = NoteDialect::Clap;
        return;
    }
    const auto outputs = notePortsExt_->count(plugin_, false);
    for (std::uint32_t k = 0; k < outputs && k <= INT16_MAX; ++k)
    {
        clap_note_port_info_t out {};
        if (notePortsExt_->get(plugin_, k, false, &out) &&
            (out.supported_dialects & (CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI)))
        {
            generatesNotes_ = true;
            break;
        }
    }
    const std::uint32_t n = notePortsExt_->count(plugin_, true);
    for (std::uint32_t k = 0; k < n && k <= INT16_MAX; ++k)
    {
        clap_note_port_info_t info {};
        if (! notePortsExt_->get(plugin_, k, true, &info))
            continue;
        const std::uint32_t d = info.supported_dialects;
        const bool midiOk = (d & CLAP_NOTE_DIALECT_MIDI) != 0;
        if ((d & CLAP_NOTE_DIALECT_CLAP) != 0)
        {
            notePort_ = static_cast<std::int16_t>(k);
            dialect_ = NoteDialect::Clap;
            midiToo_ = midiOk;
            return;
        }
        if (midiOk && dialect_ == NoteDialect::None)
        {
            notePort_ = static_cast<std::int16_t>(k);
            dialect_ = NoteDialect::Midi;
            midiToo_ = true;
        }
    }
}

void Instance::queryLatency()
{
    latency_ = latencyExt_ != nullptr && latencyExt_->get != nullptr ? latencyExt_->get(plugin_) : 0;
}

void Instance::publishSnapshot() noexcept
{
    constexpr std::size_t kMaxRetiredSnapshots = 64;
    pruneRetiredSnapshots();
    if (retiredSnapshots_.size() >= kMaxRetiredSnapshots)
    {
        const std::int64_t deadline = base::os::monotonicNs() + 5'000'000; // 5 ms bounded wait
        for (int spins = 0; spins < 100 && inAudioCall_.load(std::memory_order_seq_cst) != 0 &&
                            base::os::monotonicNs() < deadline;
             ++spins)
            base::os::sleepForNs(50000);
        pruneRetiredSnapshots();
        if (retiredSnapshots_.size() >= kMaxRetiredSnapshots)
        {
            APP_LOG_WARN(kTag, "%s: retiredSnapshots_ cap (%zu) reached while audio busy; deferring snapshot",
                         info_.id.c_str(), retiredSnapshots_.size());
            rescanParams_.store(true, std::memory_order_release);
            return;
        }
    }
    auto next = std::make_unique<ParamSnapshot>();
    next->plugin = base::routeToken(info_.id);
    next->entries.reserve(params_.size());
    for (const auto& p : params_)
    {
        const auto* old = snapshot_ ? snapshot_->find(p.id) : nullptr;
        auto base = old ? old->base : std::make_shared<ClipBase>();
        base->value.store(value(p.id), std::memory_order_release);
        std::string symbol;
        if (lv2Description_)
            for (const auto& port : lv2Description_->ports)
                if (port.index == p.id && port.input && port.type == lv2::PortType::Control)
                    symbol = port.symbol;
        next->entries.push_back({p.id, p.cookie, std::move(base), p.minValue, p.maxValue, p.stepped(),
                                 ! p.readOnly() && ! p.hidden(), std::move(symbol)});
        next->entries.back().port = base::routeToken(next->entries.back().symbol);
    }
    std::sort(next->entries.begin(), next->entries.end(),
              [](const ParamSnapshot::Entry& a, const ParamSnapshot::Entry& b) noexcept { return a.id < b.id; });
    // Dekker pattern with rtParam() (seq_cst on snapshotPub_ and inAudioCall_): if pruneRetiredSnapshots()
    // observes inAudioCall_ == 0 after this store, any subsequent audio reader is guaranteed to observe `next`.
    snapshotPub_.store(next.get(), std::memory_order_seq_cst);
    if (snapshot_ != nullptr)
        retiredSnapshots_.push_back(std::move(snapshot_));
    snapshot_ = std::move(next);
    pruneRetiredSnapshots();
}

void Instance::pruneRetiredSnapshots() noexcept
{
    if (inAudioCall_.load(std::memory_order_seq_cst) == 0)
        retiredSnapshots_.clear();
}

double Instance::effectiveValue(clap_id id) const noexcept
{
    if (const auto* e = snapshot_ ? snapshot_->find(id) : nullptr;
        e && e->base->active.load(std::memory_order_acquire))
        return e->base->effective.load(std::memory_order_acquire);
    return value(id);
}

bool Instance::automated(clap_id id) const noexcept
{
    const auto* e = snapshot_ ? snapshot_->find(id) : nullptr;
    return e != nullptr && e->base->active.load(std::memory_order_acquire);
}

void Instance::cacheValue(std::size_t index, double v) noexcept
{
    values_[index] = v;
    if (const auto* e = snapshot_ ? snapshot_->find(params_[index].id) : nullptr)
        e->base->value.store(v, std::memory_order_release);
}

std::vector<ParamValue> Instance::clipBases() const
{
    std::vector<ParamValue> out;
    if (snapshot_)
        for (const auto& e : snapshot_->entries)
            if (e.base->played.load(std::memory_order_acquire) && e.writable)
                out.push_back({e.id, value(e.id)});
    return out;
}

bool Instance::ClipBase::echo(double read, double held, double range) const noexcept
{
    const double near = 1.0e-6 * std::max(range, std::fabs(read)); // a plug-in may keep it as a float
    const double last = effective.load(std::memory_order_acquire);
    if (std::fabs(read - last) <= near || std::fabs(read - held) <= near)
        return true;
    // The one before counts only while the last had not reached the plug-in yet.
    return ! (std::fabs(held - last) <= near) && std::fabs(read - before.load(std::memory_order_acquire)) <= near;
}

std::vector<double> Instance::valuesUnderAutomation() const
{
    std::vector<double> out;
    if (snapshot_ != nullptr && std::ranges::any_of(snapshot_->entries, [](const ParamSnapshot::Entry& e) {
            return e.base->active.load(std::memory_order_acquire);
        }))
        pluginValues(out);
    return out;
}

// A state or preset sets the own values of the parameters that automation plays over at the moment, too; the plug-in
// holds them until the audio thread sends the automated ones again (loads_). A value that may be automation's own
// leaves the own value as it was.
void Instance::takeLoadedValues(std::span<const double> held) noexcept
{
    settleTouches(); // what a finger held has been replaced
    if (snapshot_ != nullptr && paramsExt_ != nullptr && paramsExt_->get_value != nullptr)
        for (const auto& e : snapshot_->entries)
        {
            const auto it = paramIndex_.find(e.id);
            double v = 0.0;
            if (it == paramIndex_.end() || ! e.base->active.load(std::memory_order_acquire) ||
                ! paramsExt_->get_value(plugin_, e.id, &v) || ! std::isfinite(v))
                continue;
            const double was = it->second < held.size() ? held[it->second] : std::numeric_limits<double>::quiet_NaN();
            if (! e.base->echo(v, was, e.high - e.low))
                cacheValue(it->second, v);
        }
    loads_.fetch_add(1, std::memory_order_acq_rel);
}

void Instance::refreshParams(bool keepQueued)
{
    checkMain("params.get_info");
    params_.clear();
    values_.clear();
    paramIndex_.clear();
    if (! keepQueued)
        reread_.clear();
    ++paramsSerial_;
    if (paramsExt_ == nullptr)
    {
        publishSnapshot();
        return;
    }
    // A host edit still queued: the plug-in gives the value before it. Counted before its values are read, so an edit
    // delivered meanwhile is in one of the two.
    const std::uint64_t delivered = keepQueued ? delivered_.load(std::memory_order_acquire) : queued_;
    const auto completed = released_.load(std::memory_order_acquire);
    const std::uint32_t n = paramsExt_->count(plugin_);
    for (std::uint32_t k = 0; k < n; ++k)
    {
        clap_param_info_t in {};
        if (! paramsExt_->get_info(plugin_, k, &in))
            continue;
        ParamInfo p;
        p.id = in.id;
        p.name = in.name;
        p.module = in.module;
        p.minValue = in.min_value;
        p.maxValue = in.max_value;
        p.defaultValue = in.default_value;
        p.flags = in.flags;
        p.cookie = in.cookie;
        double v = p.defaultValue;
        if (paramsExt_->get_value != nullptr)
            paramsExt_->get_value(plugin_, p.id, &v);
        // A rescan while a step is playing reports the temporary plug-in value.
        const auto* old = snapshot_ ? snapshot_->find(p.id) : nullptr;
        if (old && old->base->playingAt(completed))
            v = old->base->value.load(std::memory_order_acquire);
        else if (const auto* q = p.readOnly() ? nullptr : queuedAfter(p.id, delivered))
        {
            v = std::clamp(q->value, p.minValue, p.maxValue);
            readBackAfter(*q);
        }
        if (keepQueued && old && ! p.readOnly())
        {
            const double was = old->base->value.load(std::memory_order_acquire);
            const double near = 1.0e-6 * std::max(p.maxValue - p.minValue, std::fabs(v)); // it may keep it as a float
            if (std::fabs(v - was) > near && std::ranges::find(reread_, p.id, &Reread::id) == reread_.end())
                reread_.push_back({p.id, was});
        }
        paramIndex_[p.id] = params_.size();
        params_.push_back(std::move(p));
        values_.push_back(v);
    }
    moved_.reserve(params_.size()); // noteMoved() keeps one entry each
    publishSnapshot();
}

base::Result<void> Instance::activate(double sampleRate, std::uint32_t maxFrames)
{
    checkMain("activate");
    if (activated_)
        return {};
    if (const auto* tracks = trackExt_.load(std::memory_order_acquire))
        tracks->set_tracks(plugin_, base::kTracks, static_cast<std::uint32_t>(ownTrack_));
    ownTrackTold_ = ownTrack_;
    if (auto ports = queryPorts(); ! ports)
        return ports.error();
    discardClearedParamEdits();
    sampleRate_ = sampleRate;
    maxFrames_ = std::max<std::uint32_t>(maxFrames, 1);
    // Buffers for every port: the main ones are pointed at the track's audio in process().
    const auto build = [&](const std::vector<std::uint32_t>& chans, std::vector<std::vector<float*>>& ptrs,
                           std::vector<clap_audio_buffer_t>& bufs) {
        ptrs.assign(chans.size(), {});
        bufs.assign(chans.size(), clap_audio_buffer_t {});
        for (std::size_t k = 0; k < chans.size(); ++k)
        {
            for (std::uint32_t c = 0; c < chans[k]; ++c)
            {
                scratch_.emplace_back(maxFrames_, 0.0f);
                ptrs[k].push_back(scratch_.back().data());
            }
            bufs[k].channel_count = chans[k];
            bufs[k].data32 = ptrs[k].data();
        }
    };
    scratch_.clear();
    scratch_.reserve(64);
    build(ports_.inputs, inPtrs_, inBufs_);
    build(ports_.outputs, outPtrs_, outBufs_);
    routed_.assign(ports_.inputs.size(), {});
    const ProjectFiles::Opening opening(projectFiles()); // it can read them for another sample rate
    missedFiles_ = missedFiles_ || opening.missed();
    if (plugin_->activate == nullptr || ! plugin_->activate(plugin_, sampleRate_, 1, maxFrames_))
        return base::Result<void>::failure("The plug-in could not start its audio", info_.id);
    gestureReplayAt_ = gestureReplaySize_ = 0;
    if (restarting_ || restartActivationPending_)
        prepareGestureReplay();
    activated_ = true;
    restartActivationPending_ = false;
    startFailed_.store(false, std::memory_order_release); // a new activation may start
    startFailLogged_ = false;
    queryLatency(); // valid during and after activate
    latencyChanged_.store(false, std::memory_order_release);
    tailChanged_.store(true, std::memory_order_release);
    transportPlaying_ = false;
    transposeUnsent_ = true;
    audio_.store(Idle, std::memory_order_release);
    return {};
}

void Instance::deactivate()
{
    checkMain("deactivate");
    restartActivationPending_ = false;
    if (! activated_)
        return;
    // Ensure no audio-thread call is in flight before stop_processing / deactivate.
    audio_.store(Detached, std::memory_order_seq_cst);
    if (! waitForAudioQuiesce())
        return;
    pruneRetiredSnapshots();
    // The audio side must have let go (detach) or never run; if not, this thread takes its last audio call.
    if (processing_.load(std::memory_order_acquire) && plugin_->stop_processing != nullptr)
    {
        audioToken_.store(base::rt::threadToken(), std::memory_order_release);
        plugin_->stop_processing(plugin_);
    }
    processing_.store(false, std::memory_order_release);
    activated_ = false;
    settleTouches();
    if (plugin_->deactivate != nullptr)
        plugin_->deactivate(plugin_);
}

void Instance::attach() noexcept
{
    std::uint8_t s = Detached;
    if (activated_ && ! restarting_)
        audio_.compare_exchange_strong(s, Idle, std::memory_order_acq_rel);
}

void Instance::requestRestart() noexcept { restartRequested_.store(true, std::memory_order_release); }

bool Instance::detachForMainThread() noexcept
{
    std::uint8_t s = audio_.load(std::memory_order_acquire);
    if (s == Detached)
        return true;
    if (s == Idle && audio_.compare_exchange_strong(s, Detached, std::memory_order_acq_rel))
        return true;
    if (s == Running)
        audio_.compare_exchange_strong(s, DetachRequested, std::memory_order_acq_rel);
    return audio_.load(std::memory_order_acquire) == Detached;
}

void Instance::advanceRestart()
{
    if (! restarting_)
    {
        if (! restartRequested_.exchange(false, std::memory_order_acq_rel))
            return;
        restarting_ = true;
    }
    if (activated_ && ! detachForMainThread())
        return; // the next block lets go; idle() continues then
    const bool activateAgain = activated_ || restartActivationPending_;
    deactivate();
    queryExtensions();
    queryNotePorts();
    refreshParams(true);
    if (activateAgain)
    {
        // The audio side is detached: whichever thread renders next takes the queues, and its first block fades in.
        // activate() re-attaches it (publishing these); one that fails leaves it detached, so nothing calls an
        // inactive plug-in.
        toAudio_.releaseOwnership();
        fromAudio_.releaseOwnership();
        fadeIn_ = true;
    }
    if (auto r = activateAgain ? activate(sampleRate_, maxFrames_) : queryPorts(); ! r)
    {
        restartActivationPending_ = activateAgain;
        APP_LOG_ERROR(kTag, "%s: restart: %s", info_.id.c_str(), r.error().message.c_str());
    }
    restarting_ = false;
    ++restarts_;
}

void Instance::idle(std::uint32_t nowMs)
{
    checkMain("idle");
    if (callbackRequested_.exchange(false, std::memory_order_acq_rel) && plugin_->on_main_thread != nullptr)
        plugin_->on_main_thread(plugin_);
    dropEndedTouches();
    drainFromAudio();
    if (! activated_ && flushRequested_.exchange(false, std::memory_order_acq_rel) &&
        paramsExt_ != nullptr && paramsExt_->flush != nullptr)
    {
        InputEvents input;
        OutputEvents output;
        paramsExt_->flush(plugin_, input.list(), output.list());
        const auto serial = paramsSerial_;
        for (std::uint32_t k = 0; k < output.paramCount(); ++k)
            if (const auto& p = output.param(k); p.kind == OutputEvents::Param::Value && std::isfinite(p.value))
                if (auto it = paramIndex_.find(p.id); it != paramIndex_.end())
                {
                    cacheValue(it->second, p.value);
                    ++paramsSerial_;
                }
        if (paramsSerial_ != serial)
            noteStateChange();
    }
    if (rescanParams_.exchange(false, std::memory_order_acq_rel))
    {
        refreshParams(true);
        if (stateExt_ == nullptr)
            noteStateChange(); // its values may have moved: the host keeps them
    }
    if (noteNamesChanged_.exchange(false, std::memory_order_acq_rel))
        readNoteNames();
    if (rescanNotePorts_.exchange(false, std::memory_order_acq_rel))
    {
        if (activated_)
            restartRequested_.store(true, std::memory_order_release);
        else
            queryNotePorts();
    }
    if (latencyChanged_.exchange(false, std::memory_order_acq_rel) && activated_)
        restartRequested_.store(true, std::memory_order_release); // query again after the next activation
    if (activated_ && ownTrack_ != ownTrackTold_ && trackExt_.load(std::memory_order_acquire) != nullptr &&
        ! processingNow())
        restartRequested_.store(true, std::memory_order_release); // it moved: told now that nobody hears it restart
    advanceRestart();
    pumpTimers(nowMs);
    if (startFailed_.load(std::memory_order_acquire) && ! startFailLogged_)
    {
        startFailLogged_ = true;
        APP_LOG_WARN(kTag, "%s cannot start processing: it stays silent, its parameters still reach it",
                     info_.id.c_str());
    }
}

void Instance::pumpTimers(std::uint32_t nowMs)
{
    if (timerExt_ == nullptr || timerExt_->on_timer == nullptr)
        return;
    for (std::size_t k = 0; k < timers_.size(); ++k) // on_timer may unregister timers
    {
        Timer t = timers_[k];
        if (static_cast<std::int32_t>(nowMs - t.next) < 0)
            continue;
        timers_[k].next = nowMs + t.period;
        timerExt_->on_timer(plugin_, t.id);
    }
}

void Instance::settleTouches() noexcept
{
    if (snapshot_ != nullptr)
        for (const auto& e : snapshot_->entries) // an open one (odd) with the END that may still come
            e.base->settled.store((e.base->gesture.load(std::memory_order_acquire) + 1u) & ~1u, std::memory_order_release);
    touches_.clear();
    touchDrains_ = 0;
}

void Instance::dropEndedTouches()
{
    // The gestures that had ended by the last UI frame: their last values have been taken, so automation may go on.
    std::erase_if(touches_, [this](const Touch& t) {
        if ((t.gesture & 1u) != 0)
            return false;
        if (const auto* e = snapshot_ ? snapshot_->find(t.id) : nullptr)
            e->base->settled.store(t.gesture, std::memory_order_release);
        return true;
    });
    if (touchDrains_ > 0 && --touchDrains_ == 0)
        settleTouches();
}

void Instance::trackTouches()
{
    const auto changes = gestureChanges_.load(std::memory_order_acquire);
    if (std::exchange(gesturesSeen_, changes) == changes || snapshot_ == nullptr)
        return;
    // Read before the queue: the values of a gesture seen ended here are in it.
    for (const auto& e : snapshot_->entries)
    {
        const auto gesture = e.base->gesture.load(std::memory_order_acquire);
        if (! e.base->touched())
            continue;
        const auto it = std::ranges::find(touches_, e.id, &Touch::id);
        if (it != touches_.end())
            it->gesture = gesture;
        else
            touches_.push_back({e.id, gesture, false});
    }
}

void Instance::noteMoved(std::size_t index, double before)
{
    if (! params_[index].assignable())
        return;
    const double now = values_[index];
    const auto it = std::ranges::find(moved_, params_[index].id, &Moved::id);
    if (it == moved_.end())
    {
        moved_.push_back({params_[index].id, now, before, {}});
        return;
    }
    if (params_[index].stepped() && now == it->from && it->value != now)
        it->press = it->value;
    it->value = now;
}

void Instance::holdMoved(clap_id id)
{
    if (std::ranges::find(holds_, id) == holds_.end())
        holds_.push_back(id);
}

void Instance::takeMoved(std::vector<ParamValue>& out)
{
    out.clear();
    for (const auto& m : moved_)
    {
        if (m.press && m.value == m.from)
            out.push_back({m.id, *m.press});
        out.push_back({m.id, m.value});
    }
    moved_.clear();
    const auto rests = [&](clap_id id) {
        if (const auto* p = param(id);
            p != nullptr && p->assignable() && std::ranges::find(out, id, &ParamValue::id) == out.end())
            out.push_back({id, value(id)});
    };
    for (const auto& t : touches_)
        if (t.moved && (t.gesture & 1u) != 0)
            rests(t.id);
    for (const auto id : holds_)
        rests(id);
}

void Instance::setMotionRest(clap_id id, MotionRest why, bool on) noexcept
{
    const auto* e = snapshot_ ? snapshot_->find(id) : nullptr;
    if (e == nullptr)
        return;
    if (on)
        e->base->rest.fetch_or(why, std::memory_order_acq_rel);
    else
        e->base->rest.fetch_and(static_cast<std::uint8_t>(~why), std::memory_order_acq_rel);
}

void Instance::drainFromAudio()
{
    trackTouches();
    // The audio thread pushes a plug-in's values before it raises the flag: the flag first, so a value pushed after
    // the queue was emptied leaves the flag raised for the next drain.
    const bool edited = pluginEdited_.exchange(false, std::memory_order_acq_rel);
    const std::uint64_t delivered = delivered_.load(std::memory_order_acquire); // every report before it is queued
    Report r {};
    const auto& p = r.param;
    bool any = false, own = false, ownEdit = false;
    while (fromAudio_.pop(r))
        if (p.kind == OutputEvents::Param::Value && std::isfinite(p.value))
            if (auto it = paramIndex_.find(p.id); it != paramIndex_.end())
            {
                if (const auto* q = queuedAfter(p.id, r.after))
                {
                    readBackAfter(*q);
                    continue;
                }
                double before = values_[it->second];
                if (const auto told = std::ranges::find(reread_, p.id, &Reread::id); told != reread_.end())
                {
                    before = told->from;
                    reread_.erase(told);
                }
                const bool changed = ! params_[it->second].readOnly() && before != p.value;
                own = own || changed;
                if (changed && ! p.derived)
                {
                    ownEdit = true;
                    recent_.remember(params_[it->second]);
                }
                cacheValue(it->second, p.value);
                any = true;
                const auto touch = std::ranges::find(touches_, p.id, &Touch::id);
                if (! p.derived && (changed || touch != touches_.end()))
                {
                    noteMoved(it->second, before); // in a gesture also where it already was: the finger holds it there
                    if (touch != touches_.end())
                        touch->moved = true;
                }
            }
    reportsRead_ = delivered;
    readBack(delivered);
    if (any)
        ++paramsSerial_;
    // CLAP: a parameter the plug-in changed changes its state, with clap.state or without. An edit (made on its own
    // screen, say) is to be saved, whether or not the plug-in calls mark_dirty for it too. Values it derived alone are
    // no edits (stateEdits), only counted: its own sequence may choose some at every bar, and playing it leaves nothing
    // to save.
    if (own)
        edits_.fetch_add(1, std::memory_order_acq_rel);
    if (own && ! ownEdit)
        derived_.fetch_add(1, std::memory_order_acq_rel);
    if (ownEdit)
        dirty_.store(true, std::memory_order_release);
    // A plug-in without clap.state that changed its own values (not the engine's automation): the host's params-v1
    // state is out of date.
    if (edited && stateExt_ == nullptr)
        noteStateChange();
}

void Instance::readBackAfter(const Queued& edit)
{
    if (const auto it = std::ranges::find(readBack_, edit.id, &Queued::id); it != readBack_.end())
        *it = edit;
    else
        readBack_.push_back(edit);
}

void Instance::readBack(std::uint64_t delivered)
{
    if (readBack_.empty())
        return;
    // Sample before get_value. A release crossing the read still counts as automation.
    const auto completed = released_.load(std::memory_order_acquire);
    std::size_t waiting = 0;
    for (const auto edit : readBack_)
    {
        const auto* later = queuedAfter(edit.id, delivered);
        if (later != nullptr || edit.seq > delivered)
        {
            readBack_[waiting++] = later != nullptr ? *later : edit;
            continue;
        }
        const auto it = paramIndex_.find(edit.id);
        double v = 0.0;
        if (it == paramIndex_.end() || paramsExt_->get_value == nullptr ||
            ! paramsExt_->get_value(plugin_, edit.id, &v) || ! std::isfinite(v))
            continue;
        const auto& p = params_[it->second];
        const double near = 1.0e-6 * std::max(p.maxValue - p.minValue, std::fabs(v)); // it may keep it as a float
        if (std::fabs(v - values_[it->second]) <= near)
            continue;
        // A completed lane can have the very value to which the plug-in just limited a turn.
        // Check the lifetime of the automation, not the last two numbers it sent.
        if (const auto* e = snapshot_ ? snapshot_->find(edit.id) : nullptr; e && e->base->playingAt(completed))
            continue;
        cacheValue(it->second, v);
        ++paramsSerial_;
        if (stateExt_ == nullptr)
            noteStateChange(); // the host keeps its values
    }
    readBack_.resize(waiting);
}

void Instance::discardClearedParamEdits()
{
    if (clearedParamIds_.empty())
        return;
    // Inactive after detach. Retire the old queue's sequence numbers and requeue IDs that still apply.
    struct PendingEdit
    {
        OutputEvents::Param event;
        std::uint64_t sequence;
    };
    std::array<PendingEdit, decltype(toAudio_)::capacity()> kept;
    std::size_t count = 0;
    OutputEvents::Param p {};
    const auto delivered = delivered_.load(std::memory_order_acquire);
    std::erase_if(gestures_, [&](const Gesture& g) {
        const auto* info = param(g.id);
        return (g.end != 0 && g.end <= delivered) || info == nullptr || info->readOnly() ||
               std::ranges::find(clearedParamIds_, g.id) != clearedParamIds_.end();
    });
    auto sequence = delivered;
    toAudio_.releaseOwnership();
    while (toAudio_.pop(p))
    {
        ++sequence;
        if (std::ranges::find(clearedParamIds_, p.id) == clearedParamIds_.end())
            kept[count++] = {p, sequence};
    }
    clearedParamIds_.clear();
    delivered_.store(queued_, std::memory_order_release);
    queuedValues_.clear();
    for (std::size_t k = 0; k < count; ++k)
    {
        const auto& [edit, previousSequence] = kept[k];
        const auto found = paramIndex_.find(edit.id);
        if (found == paramIndex_.end() || params_[found->second].readOnly() || ! toAudio_.push(edit))
            continue;
        ++queued_;
        for (auto& g : gestures_)
        {
            if (g.begin == previousSequence)
                g.begin = queued_;
            if (g.end == previousSequence)
                g.end = queued_;
        }
        if (edit.kind == OutputEvents::Param::Value)
        {
            cacheValue(found->second, edit.value);
            queuedValues_.push_back({queued_, edit.id, edit.value});
        }
    }
    toAudio_.releaseOwnership();
}

void Instance::flushQueuedEdits() noexcept
{
    if (activated_ || delivered_.load(std::memory_order_acquire) == queued_ || paramsExt_ == nullptr ||
        paramsExt_->flush == nullptr)
        return;
    discardClearedParamEdits();
    toAudio_.releaseOwnership();
    OutputEvents::Param p {};
    for (bool more = true; more;)
    {
        InputEvents in;
        OutputEvents out;
        while (more && in.size() < InputEvents::kCapacity)
        {
            more = toAudio_.pop(p);
            const auto* info = more ? param(p.id) : nullptr;
            if (info != nullptr && p.kind == OutputEvents::Param::Value)
                in.paramValue(0, p.id, p.value, info->cookie);
            else if (info != nullptr)
                in.paramGesture(p.kind == OutputEvents::Param::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                     : CLAP_EVENT_PARAM_GESTURE_END,
                                0, p.id);
        }
        paramsExt_->flush(plugin_, in.list(), out.list());
    }
    delivered_.store(queued_, std::memory_order_release);
    toAudio_.releaseOwnership();
}

const Instance::Queued* Instance::queuedAfter(clap_id id, std::uint64_t edits) const noexcept
{
    for (auto q = queuedValues_.rbegin(); q != queuedValues_.rend() && q->seq > edits; ++q)
        if (q->id == id)
            return std::ranges::find(clearedParamIds_, id) == clearedParamIds_.end() ? &*q : nullptr;
    return nullptr;
}

const ParamInfo* Instance::param(clap_id id) const noexcept
{
    const auto it = paramIndex_.find(id);
    return it != paramIndex_.end() ? &params_[it->second] : nullptr;
}

double Instance::value(clap_id id) const noexcept
{
    const auto it = paramIndex_.find(id);
    return it != paramIndex_.end() ? values_[it->second] : 0.0;
}

std::string Instance::valueText(clap_id id, double v) const
{
    char buf[64] {};
    if (paramsExt_ != nullptr && paramsExt_->value_to_text != nullptr &&
        paramsExt_->value_to_text(plugin_, id, v, buf, sizeof(buf)))
        return buf;
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

void Instance::pluginValues(std::vector<double>& out) const
{
    checkMain("params.get_value");
    out.resize(params_.size());
    for (std::size_t k = 0; k < params_.size(); ++k)
    {
        double v = values_[k];
        if (paramsExt_ != nullptr && paramsExt_->get_value != nullptr &&
            ! paramsExt_->get_value(plugin_, params_[k].id, &v))
            v = values_[k];
        out[k] = v;
    }
}

int Instance::adoptPluginValues(std::span<const double> before, bool held)
{
    if (before.size() != params_.size() || paramsExt_ == nullptr || paramsExt_->get_value == nullptr)
        return 0;
    int taken = 0;
    for (std::size_t k = 0; k < params_.size(); ++k)
    {
        double v = before[k];
        if (! paramsExt_->get_value(plugin_, params_[k].id, &v) || v == before[k] || ! std::isfinite(v))
            continue;
        if (const auto* e = snapshot_ ? snapshot_->find(params_[k].id) : nullptr;
            e != nullptr && e->base->active.load(std::memory_order_acquire) &&
            e->base->echo(v, before[k], e->high - e->low))
            continue; // automation moved it meanwhile
        ++taken;
        recent_.remember(params_[k]);
        if (params_[k].readOnly() || ! activated_ || ! queueParam(OutputEvents::Param::Value, params_[k].id, v))
        {
            // Read-only, or inactive (the plug-in already holds it: nothing to supersede), or the queue is full.
            cacheValue(k, v);
            ++paramsSerial_;
            noteStateChange();
        }
        noteMoved(k, before[k]);
        if (held)
            holdMoved(params_[k].id);
    }
    return taken;
}

bool Instance::queueParam(OutputEvents::Param::Kind kind, clap_id id, double v) noexcept
{
    const auto it = paramIndex_.find(id);
    if (it == paramIndex_.end() || params_[it->second].readOnly())
        return false;
    const ParamInfo& p = params_[it->second];
    if (kind == OutputEvents::Param::Value)
    {
        if (! std::isfinite(v))
            return false;
        v = std::clamp(v, p.minValue, p.maxValue);
        if (p.stepped())
            v = std::round(v);
        flushQueuedEdits();
        // Before recycling a full edit history, consume reports that can still predate those edits.
        // Do this before publishing the next turn so it cannot be counted as delivered by this drain.
        if (activated_ && queuedValues_.size() == queuedValues_.capacity())
            drainFromAudio();
    }
    if (activated_ && ! toAudio_.push({kind, false, id, v}))
        return false;
    if (kind == OutputEvents::Param::Value)
    {
        cacheValue(it->second, v);
        ++paramsSerial_;
        noteStateChange(); // the plug-in's state changes with it
    }
    if (! activated_)
    {
        // Not active: CLAP lets the main thread flush (only the value matters, gestures are for automation).
        if (kind == OutputEvents::Param::Value && paramsExt_->flush != nullptr)
        {
            InputEvents in;
            OutputEvents out;
            in.paramValue(0, id, v, p.cookie);
            paramsExt_->flush(plugin_, in.list(), out.list());
        }
        return true;
    }
    ++queued_;
    if (kind == OutputEvents::Param::Value)
    {
        // The queue is FIFO. Keep the prefix until every older report has been read.
        const auto keep = std::find_if(queuedValues_.begin(), queuedValues_.end(),
                                       [this](const Queued& q) { return q.seq > reportsRead_; });
        queuedValues_.erase(queuedValues_.begin(), keep);
        if (queuedValues_.size() < queuedValues_.capacity())
            queuedValues_.push_back({queued_, id, v});
    }
    processRequested_.store(true, std::memory_order_release);
    return true;
}

bool Instance::beginEdit(clap_id id) noexcept
{
    if (! hasEditRoom(2))
        return false;
    if (! queueParam(OutputEvents::Param::Begin, id, 0.0))
        return false;
    const auto delivered = delivered_.load(std::memory_order_acquire);
    std::erase_if(gestures_, [id, delivered](const Gesture& g) {
        return g.end == 0 ? g.id == id : g.end <= delivered;
    });
    if (activated_ && gestures_.size() < gestures_.capacity())
        gestures_.push_back({id, queued_});
    return true;
}

void RecentParams::remember(const ParamInfo& p) noexcept
{
    if (p.id == ids[newest] || ! p.assignable())
        return;
    newest = 1 - newest;
    ids[newest] = p.id;
}

bool Instance::edit(clap_id id, double v) noexcept
{
    const auto before = value(id);
    if (! queueParam(OutputEvents::Param::Value, id, v))
        return false;
    if (value(id) != before)
        recent_.remember(*param(id));
    noteMoved(paramIndex_.find(id)->second, before);
    return true;
}

bool Instance::setValue(clap_id id, double value) noexcept
{
    if (! std::isfinite(value) || ! hasEditRoom(3))
        return false;
    if (! beginEdit(id))
        return false;
    const bool ok = edit(id, value);
    const bool ended = endEdit(id);
    return ok && ended;
}

bool Instance::endEdit(clap_id id) noexcept
{
    if (! queueParam(OutputEvents::Param::End, id, 0.0))
        return false;
    const auto open = std::ranges::find_if(gestures_, [id](const Gesture& g) { return g.id == id && g.end == 0; });
    if (open != gestures_.end())
    {
        if (activated_)
            open->end = queued_;
        else
            gestures_.erase(open);
    }
    return true;
}

void Instance::prepareGestureReplay() noexcept
{
    const auto delivered = delivered_.load(std::memory_order_acquire);
    std::erase_if(gestures_, [&](const Gesture& g) {
        const auto* info = param(g.id);
        return (g.end != 0 && g.end <= delivered) || info == nullptr || info->readOnly();
    });
    for (const auto& g : gestures_)
        if (g.begin <= delivered)
            gestureReplay_[gestureReplaySize_++] = g.id;
    if (gestureReplaySize_ != 0)
        processRequested_.store(true, std::memory_order_release);
}

bool Instance::canLoadPresets() const noexcept
{
    const auto* ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD));
    if (ext == nullptr)
        ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD_COMPAT));
    return ext != nullptr && ext->from_location != nullptr;
}

base::Result<void> Instance::loadPreset(std::uint32_t kind, const std::string& location, const std::string& loadKey)
{
    checkMain("preset_load.from_location");
    const auto* ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD));
    if (ext == nullptr)
        ext = static_cast<const clap_plugin_preset_load_t*>(extension(CLAP_EXT_PRESET_LOAD_COMPAT));
    if (ext == nullptr || ext->from_location == nullptr)
        return base::Result<void>::failure("The plug-in cannot load presets", info_.id);
    presetError_.clear();
    flushQueuedEdits();
    const auto held = valuesUnderAutomation();
    const char* loc = kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE ? location.c_str() : nullptr;
    if (! ext->from_location(plugin_, kind, loc, loadKey.empty() ? nullptr : loadKey.c_str()))
        return base::Result<void>::failure(presetError_.empty() ? "The plug-in could not load the preset" : presetError_,
                                           location + " " + loadKey);
    takeLoadedValues(held);
    refreshParams();
    noteStateChange();
    processRequested_.store(true, std::memory_order_release);
    return {};
}

bool Instance::canSaveState() const noexcept
{
    return stateExt_ != nullptr || (paramsExt_ != nullptr && paramsExt_->flush != nullptr);
}

base::Result<std::vector<std::byte>> Instance::saveState()
{
    checkMain("state.save");
    if (stateExt_ == nullptr)
        return saveParamsState(); // from the cache: the queued edits are in it
    std::uint64_t delivered = 0;
    auto live = saveClapState(delivered);
    const auto bases = clipBases();
    if (! live || bases.empty())
        return live;
    auto result = saveThroughCopy(live.value(), delivered, bases);
    if (! result)
        dirty_.store(true, std::memory_order_release);
    return result;
}

base::Result<std::vector<std::byte>> Instance::saveSettledState(std::uint32_t waitMs,
                                                              std::span<const ParamValue> finalValues)
{
    checkMain("state.save");
    if (stateExt_ == nullptr)
        return saveParamsState(finalValues);
    // The audio thread takes queued edits at its next block: wait for it while it can (active and attached).
    const std::uint64_t target = queued_;
    if (activated_ && delivered_.load(std::memory_order_acquire) != target &&
        audio_.load(std::memory_order_acquire) != Detached)
    {
        const std::int64_t until = base::os::monotonicNs() + static_cast<std::int64_t>(waitMs) * 1000000;
        while (delivered_.load(std::memory_order_acquire) != target && base::os::monotonicNs() < until)
            base::os::sleepForNs(250000);
    }
    std::uint64_t delivered = 0;
    auto live = saveClapState(delivered);
    auto bases = clipBases();
    if (! live || (delivered == target && finalValues.empty() && bases.empty()))
        return live;
    bases.insert(bases.end(), finalValues.begin(), finalValues.end());
    auto result = saveThroughCopy(live.value(), delivered, bases);
    if (! result)
        dirty_.store(true, std::memory_order_release);
    return result;
}

base::Result<std::vector<std::byte>> Instance::saveThroughCopy(std::span<const std::byte> live, std::uint64_t delivered,
                                                            std::span<const ParamValue> finalValues)
{
    // A temporary inactive instance: the live state, then every value queued after the first `delivered` events (an
    // edit delivered while the live state was saved is applied again: the same absolute value), then its state. The
    // live instance keeps its dirty flag (saveClapState saw edits undelivered).
    auto copy = Instance::create(*registry_, info_.path, info_.id, role_, hostInfo_);
    if (! copy)
    {
        APP_LOG_WARN(kTag, "%s: cannot save the queued edits (no second instance: %s)", info_.id.c_str(),
                     copy.error().message.c_str());
        return copy.error();
    }
    auto& c = *copy.value();
    if (auto r = c.loadState(live); ! r)
    {
        APP_LOG_WARN(kTag, "%s: cannot save the queued edits (%s)", info_.id.c_str(),
                     r.error().message.c_str());
        return r.error();
    }
    for (const auto& q : queuedValues_)
        if (q.seq > delivered)
            c.queueParam(OutputEvents::Param::Value, q.id, q.value); // inactive: a main-thread flush
    for (const auto& v : finalValues)
        if (! c.edit(v.id, v.value))
            return base::Result<std::vector<std::byte>>::failure("Could not save the pending parameter", info_.id);
    std::uint64_t ignored = 0;
    return c.saveClapState(ignored);
}

base::Result<std::vector<std::byte>> Instance::saveClapState(std::uint64_t& delivered)
{
    drainFromAudio(); // what it has reported by now is in the state: no reason to save again
    delivered = delivered_.load(std::memory_order_acquire); // edits the plug-in has processed before this call
    std::vector<std::byte> bytes;
    clap_ostream_t os {};
    os.ctx = &bytes;
    os.write = [](const clap_ostream_t* s, const void* buf, std::uint64_t size) noexcept -> std::int64_t {
        auto& v = *static_cast<std::vector<std::byte>*>(s->ctx);
        try
        {
            const auto* b = static_cast<const std::byte*>(buf);
            v.insert(v.end(), b, b + size);
        }
        catch (...)
        {
            return -1;
        }
        return static_cast<std::int64_t>(size);
    };
    if (! stateExt_->save(plugin_, &os))
        return base::Result<std::vector<std::byte>>::failure("The plug-in could not save its state", info_.id);
    if (delivered == queued_)
        clearDirty(); // else the next save takes the edits the audio thread has not delivered yet
    return dso_ == nullptr ? bytes : registry_->files().fromPlugin({info_.id, sharedFolderOf(info_.path)}, bytes, files_);
}

ProjectFiles* Instance::projectFiles() const { return dso_ != nullptr && namesFiles(info_.id) ? &registry_->files() : nullptr; }

bool Instance::missedCopies() const
{
    const auto* project = projectFiles();
    return project != nullptr && project->missedCopyOf(files_, missedFiles_);
}

base::Result<void> Instance::loadState(std::span<const std::byte> bytes)
{
    // Older projects also saved bare params-v1 for the built-in LV2 adapter, which owns no CLAP DSO.
    if ((stateExt_ == nullptr || dso_ == nullptr) && isParamsState(bytes))
        return loadParamsState(bytes);
    return loadNativeState(bytes);
}

base::Result<void> Instance::loadNativeState(std::span<const std::byte> bytes)
{
    checkMain("state.load");
    if (stateExt_ == nullptr)
        return base::Result<void>::failure("The plug-in cannot load a state", info_.id);
    const ProjectFiles::Opening opening(projectFiles());
    missedFiles_ = opening.missed();
    std::vector<std::byte> named;
    if (dso_ != nullptr)
        bytes = named = registry_->files().toPlugin({info_.id, sharedFolderOf(info_.path)}, bytes, files_);
    struct Reader
    {
        std::span<const std::byte> data;
        std::size_t pos = 0;
    } r {bytes};
    clap_istream_t is {};
    is.ctx = &r;
    is.read = [](const clap_istream_t* s, void* buf, std::uint64_t size) noexcept -> std::int64_t {
        auto& rd = *static_cast<Reader*>(s->ctx);
        const std::size_t n = std::min<std::size_t>(rd.data.size() - rd.pos, static_cast<std::size_t>(size));
        if (n > 0)
            std::memcpy(buf, rd.data.data() + rd.pos, n);
        rd.pos += n;
        return static_cast<std::int64_t>(n);
    };
    flushQueuedEdits();
    const auto held = valuesUnderAutomation();
    if (! stateExt_->load(plugin_, &is))
        return base::Result<void>::failure("The plug-in rejected the saved state", info_.id);
    takeLoadedValues(held);
    refreshParams();
    edits_.fetch_add(1, std::memory_order_acq_rel); // another state, clean
    clearDirty();
    processRequested_.store(true, std::memory_order_release);
    return {};
}

base::Result<std::vector<std::byte>> Instance::saveParamsState(std::span<const ParamValue> finalValues)
{
    using R = base::Result<std::vector<std::byte>>;
    // Only a plug-in that can take the values back (flush) is given a params-v1 state, as in PR #16.
    if (paramsExt_ == nullptr || paramsExt_->flush == nullptr)
        return R::failure("The plug-in cannot save its state", info_.id);
    drainFromAudio(); // the values it reported since the last UI frame
    std::vector<ParamValue> values;
    for (std::size_t k = 0; k < params_.size(); ++k)
        if (! params_[k].readOnly())
            values.push_back({params_[k].id, values_[k]}); // the cache: host edits not yet processed included
    for (const auto& v : finalValues)
        if (auto it = std::ranges::find(values, v.id, &ParamValue::id); it != values.end())
            it->value = v.value;
    const std::string text = encodeParamsState(values);
    const auto* b = reinterpret_cast<const std::byte*>(text.data());
    clearDirty();
    return std::vector<std::byte>(b, b + text.size());
}

base::Result<void> Instance::loadParamsState(std::span<const std::byte> bytes)
{
    checkMain("params state load");
    using R = base::Result<void>;
    std::vector<ParamValue> saved;
    if (! decodeParamsState({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, saved))
        return R::failure("The plug-in rejected the saved state", info_.id);
    if (paramsExt_ == nullptr || paramsExt_->flush == nullptr)
        return R::failure("The plug-in cannot load a state", info_.id);
    std::vector<ParamValue> apply; // the writable parameters it still has, clamped (PR #16; unknown ids are skipped)
    std::vector<void*> cookies;    // their cookies, from the same lookup
    for (const auto& v : saved)
        if (const ParamInfo* p = param(v.id); p != nullptr && ! p->readOnly())
        {
            apply.push_back({v.id, std::clamp(v.value, p->minValue, p->maxValue)});
            cookies.push_back(p->cookie);
        }
    if (apply.empty())
    {
        processRequested_.store(true, std::memory_order_release);
        return {};
    }
    if (! activated_)
    {
        // Not active: one main-thread flush, as CLAP allows (bringUp loads the state before activate()), in lists
        // the event list holds.
        flushQueuedEdits();
        for (std::size_t from = 0; from < apply.size(); from += InputEvents::kCapacity)
        {
            InputEvents in;
            OutputEvents out;
            const std::size_t to = std::min(apply.size(), from + InputEvents::kCapacity);
            for (std::size_t k = from; k < to; ++k)
                in.paramValue(0, apply[k].id, apply[k].value, cookies[k]);
            paramsExt_->flush(plugin_, in.list(), out.list());
        }
        refreshParams();
    }
    else
    {
        // Active: host edits to the audio thread (process() or, if it cannot start, its flush), all or none.
        if (apply.size() > toAudio_.capacity() - toAudio_.sizeApprox())
            return R::failure("The plug-in is busy", info_.id);
        for (const auto& v : apply)
            queueParam(OutputEvents::Param::Value, v.id, v.value);
    }
    edits_.fetch_add(1, std::memory_order_acq_rel); // another state, clean
    clearDirty();
    processRequested_.store(true, std::memory_order_release);
    return {};
}

bool Instance::setOfflineRender(bool offline)
{
    checkMain("render.set");
    renderOffline_ = offline; // asked, for the diagnostics' label
    if (renderExt_ == nullptr || renderExt_->set == nullptr)
        return false;
    const bool set = renderExt_->set(plugin_, offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME);
    if (set && ! activated_) // read by the audio side, which runs it only once it is active
        offline_ = offline;
    return set;
}
} // namespace plugin::clap
