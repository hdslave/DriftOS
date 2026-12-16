#include "plugin/lv2/Adapter.h"

#include "base/Limits.h"
#include "base/Log.h"
#include "base/os/DynLib.h"
#include "base/os/Event.h"
#include "base/os/Memory.h"
#include "base/os/Poller.h"
#include "base/rt/RealtimeContract.h"
#include "base/rt/SpscQueue.h"
#include "plugin/clap/ParamsState.h"
#include "plugin/lv2/Metadata.h"
#include "plugin/lv2/State.h"

#include <clap/ext/audio-ports.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/ext/render.h>
#include <clap/ext/state.h>
#include <clap/plugin-features.h>
#include <lv2/atom/atom.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/options/options.h>
#include <lv2/time/time.h>
#include <lv2/urid/urid.h>
#include <lv2/worker/worker.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace plugin::lv2
{
namespace
{
constexpr std::uint32_t kAtomBytes = 8192;
constexpr std::uint32_t kWorkerBytes = 2048;
constexpr std::size_t kUrids = 512;

class Urids
{
public:
    LV2_URID map(std::string_view uri)
    {
        if (const auto existing = find(uri); existing != 0)
            return existing;
        // Plug-ins normally resolve URIs during instantiation. A new mapping needs memory and a writer lock.
        if (uri.empty() || uri.size() > 4096 || base::rt::isRealtimeThread())
            return 0;
        const std::lock_guard lock(mutex_);
        if (const auto existing = find(uri); existing != 0)
            return existing;
        const auto n = count_.load(std::memory_order_relaxed);
        if (n == values_.size())
            return 0;
        values_[n] = uri;
        count_.store(n + 1, std::memory_order_release);
        return n + 1;
    }

    const char* unmap(LV2_URID id) const noexcept
    {
        return id > 0 && id <= count_.load(std::memory_order_acquire) ? values_[id - 1].c_str() : nullptr;
    }

private:
    LV2_URID find(std::string_view uri) const noexcept
    {
        const auto count = count_.load(std::memory_order_acquire);
        for (LV2_URID i = 0; i < count; ++i)
            if (values_[i] == uri)
                return i + 1;
        return 0;
    }

    std::array<std::string, kUrids> values_;
    std::atomic<LV2_URID> count_{0};
    std::mutex mutex_;
};

struct Packet
{
    std::uint32_t size = 0;
    std::array<std::byte, kWorkerBytes> data;
};

struct Work
{
    base::rt::SpscQueue<Packet, 64> jobs, responses;
    base::os::Event ready;
    std::atomic<bool> quit{false};
    std::thread thread;
};

struct RuntimePort
{
    float control = 0;
    std::atomic<float> value{0};
    std::array<float, base::kBlockFrames> audio{};
    std::unique_ptr<std::uint64_t[]> atom;
};

template <typename T> struct Property
{
    LV2_URID key, context = 0;
    LV2_Atom value;
    alignas(8) T data;
    Property(LV2_URID property, LV2_URID type, T v) : key(property), value{sizeof(T), type}, data(v) {}
};

class Adapter
{
public:
    Adapter(Description description, base::os::DynLib lib, const LV2_Descriptor& descriptor, const clap_host_t& host)
        : desc_(std::move(description)), lib_(std::move(lib)), lv2_(descriptor), host_(host), id_(desc_.id()),
          ports_(std::make_unique<RuntimePort[]>(desc_.ports.size()))
    {
        if (desc_.instrument)
            features_[0] = CLAP_PLUGIN_FEATURE_INSTRUMENT;
        if (desc_.effect)
            features_[desc_.instrument ? 1 : 0] = CLAP_PLUGIN_FEATURE_AUDIO_EFFECT;
        clapDesc_ = {CLAP_VERSION, id_.c_str(), desc_.name.c_str(), "LV2", nullptr, nullptr, nullptr,
                     nullptr,      nullptr,     features_.data()};
        clap_ = {&clapDesc_,
                 this,
                 [](const clap_plugin_t*) { return true; },
                 [](const clap_plugin_t* p) { delete &self(p); },
                 [](const clap_plugin_t* p, double rate, std::uint32_t min, std::uint32_t max)
                 { return self(p).activate(rate, min, max); },
                 [](const clap_plugin_t* p) { self(p).deactivate(); },
                 [](const clap_plugin_t*) { return true; },
                 [](const clap_plugin_t*) {},
                 [](const clap_plugin_t* p) { self(p).panic_ = true; },
                 [](const clap_plugin_t* p, const clap_process_t* block) { return self(p).process(*block); },
                 extension,
                 [](const clap_plugin_t* p) { self(p).onMainThread(); }};

        for (std::size_t i = 0; i < desc_.ports.size(); ++i)
        {
            const auto& port = desc_.ports[i];
            auto& rt = ports_[i];
            rt.control = port.initial;
            rt.value.store(port.initial, std::memory_order_relaxed);
            if (port.type == PortType::Control && port.input)
                params_.push_back(i);
            if (port.type == PortType::Audio)
                (port.input ? input_ : output_).push_back(i);
            if (port.type == PortType::Sequence)
                rt.atom = std::make_unique<std::uint64_t[]>(kAtomBytes / sizeof(std::uint64_t));
        }
        sequence_ = urids_.map(LV2_ATOM__Sequence);
        chunk_ = urids_.map(LV2_ATOM__Chunk);
        midi_ = urids_.map(LV2_MIDI__MidiEvent);
        object_ = urids_.map(LV2_ATOM__Object);
        float_ = urids_.map(LV2_ATOM__Float);
        int_ = urids_.map(LV2_ATOM__Int);
        long_ = urids_.map(LV2_ATOM__Long);
        stateChanged_ = urids_.map(LV2_STATE__StateChanged);
        position_ = urids_.map(LV2_TIME__Position);
        frame_ = urids_.map(LV2_TIME__frame);
        bpm_ = urids_.map(LV2_TIME__beatsPerMinute);
        speed_ = urids_.map(LV2_TIME__speed);
        bar_ = urids_.map(LV2_TIME__bar);
        barBeat_ = urids_.map(LV2_TIME__barBeat);
        beatUnit_ = urids_.map(LV2_TIME__beatUnit);
        beatsPerBar_ = urids_.map(LV2_TIME__beatsPerBar);
        opts_ = {{{LV2_OPTIONS_INSTANCE, 0, urids_.map(LV2_BUF_SIZE__minBlockLength), sizeof(int), int_, &min_},
                  {LV2_OPTIONS_INSTANCE, 0, urids_.map(LV2_BUF_SIZE__maxBlockLength), sizeof(int), int_, &max_},
                  {LV2_OPTIONS_INSTANCE, 0, urids_.map(LV2_BUF_SIZE__nominalBlockLength), sizeof(int), int_, &max_},
                  {LV2_OPTIONS_INSTANCE, 0, urids_.map(LV2_BUF_SIZE__sequenceSize), sizeof(int), int_, &atomSize_},
                  {}}};
        lv2Features_ = {
            &mapFeature_, &unmapFeature_, &blockFeature_, &optionsFeature_, desc_.worker ? &workerFeature_ : nullptr,
            nullptr};
        if (lv2_.extension_data != nullptr)
            state_ = static_cast<const LV2_State_Interface*>(lv2_.extension_data(LV2_STATE__interface));
        if (state_ != nullptr && (state_->save == nullptr || state_->restore == nullptr))
            state_ = nullptr;
        bundlePath_ = desc_.bundle + '/'; // LV2 requires a trailing directory separator.
    }

    ~Adapter() { deactivate(); }
    const clap_plugin_t* plugin() const noexcept { return &clap_; }
    const Description& description() const noexcept { return desc_; }

private:
    static Adapter& self(const clap_plugin_t* p) noexcept { return *static_cast<Adapter*>(p->plugin_data); }

    bool openInstance()
    {
        instance_ = lv2_.instantiate(&lv2_, sampleRate_, bundlePath_.c_str(), lv2Features_.data());
        if (instance_ == nullptr)
            return false;
        if (desc_.worker && lv2_.extension_data != nullptr)
            worker_ = static_cast<const LV2_Worker_Interface*>(lv2_.extension_data(LV2_WORKER__interface));
        if (desc_.worker && (worker_ == nullptr || worker_->work == nullptr))
        {
            const bool required =
                std::find(desc_.required.begin(), desc_.required.end(), LV2_WORKER__schedule) != desc_.required.end();
            if (required)
            {
                deactivate();
                return false;
            }
            worker_ = nullptr;
        }
        for (std::size_t i = 0; i < desc_.ports.size(); ++i)
        {
            auto& rt = ports_[i];
            void* buffer = nullptr;
            switch (desc_.ports[i].type)
            {
            case PortType::Audio:
                buffer = rt.audio.data();
                break;
            case PortType::Control:
                rt.control = rt.value.load(std::memory_order_relaxed);
                buffer = &rt.control;
                break;
            case PortType::Sequence:
                buffer = rt.atom.get();
                break;
            case PortType::Unsupported:
                break;
            }
            lv2_.connect_port(instance_, desc_.ports[i].index, buffer);
        }
        return true;
    }

    bool activate(double rate, std::uint32_t min, std::uint32_t max)
    {
        if (max > base::kBlockFrames || min == 0 || min > max)
            return false;
        sampleRate_ = rate;
        min_ = static_cast<int>(min);
        max_ = static_cast<int>(max);
        if (! openInstance())
            return false;
        if (state_ != nullptr && havePendingState_ && ! restoreProperties())
        {
            APP_LOG_WARN("lv2", "%s rejected saved native state; retrying with its defaults and saved controls",
                         desc_.uri.c_str());
            // A failed restore can leave the plug-in partially modified. Start with a fresh LV2 instance.
            deactivate();
            pending_.clear();
            havePendingState_ = false;
            if (! openInstance())
                return false;
        }
        try
        {
            if (worker_ != nullptr && ! offline_)
            {
                work_ = std::make_unique<Work>();
                if (! work_->ready.valid())
                {
                    deactivate();
                    return false;
                }
                work_->thread = std::thread([this] { workerLoop(); });
            }
        }
        catch (...)
        {
            deactivate();
            return false;
        }
        if (lv2_.activate != nullptr)
            lv2_.activate(instance_);
        active_ = true;
        return true;
    }

    void deactivate()
    {
        if (work_)
        {
            work_->quit.store(true, std::memory_order_release);
            work_->ready.signal();
            if (work_->thread.joinable())
                work_->thread.join();
            work_.reset();
        }
        if (instance_ != nullptr)
        {
            if (active_ && lv2_.deactivate != nullptr)
                lv2_.deactivate(instance_);
            lv2_.cleanup(instance_);
            instance_ = nullptr;
        }
        active_ = false;
        worker_ = nullptr;
    }

    static LV2_Worker_Status enqueue(base::rt::SpscQueue<Packet, 64>& queue, std::uint32_t size,
                                     const void* data) noexcept
    {
        if (size > kWorkerBytes || (size != 0 && data == nullptr))
            return LV2_WORKER_ERR_NO_SPACE;
        Packet packet{};
        packet.size = size;
        if (size != 0)
            std::memcpy(packet.data.data(), data, size);
        return queue.push(packet) ? LV2_WORKER_SUCCESS : LV2_WORKER_ERR_NO_SPACE;
    }

    LV2_Worker_Status schedule(std::uint32_t size, const void* data) noexcept
    {
        if (worker_ == nullptr || instance_ == nullptr)
            return LV2_WORKER_ERR_UNKNOWN;
        if (offline_)
            return worker_->work(instance_, respondImmediately, this, size, data);
        if (! work_)
            return LV2_WORKER_ERR_UNKNOWN;
        const auto result = enqueue(work_->jobs, size, data);
        if (result == LV2_WORKER_SUCCESS)
            work_->ready.signal(); // the host's nonblocking eventfd wake
        return result;
    }

    static LV2_Worker_Status respondImmediately(LV2_Worker_Respond_Handle handle, std::uint32_t size,
                                            const void* data) noexcept
    {
        auto& a = *static_cast<Adapter*>(handle);
        return a.worker_->work_response != nullptr ? a.worker_->work_response(a.instance_, size, data)
                                                   : LV2_WORKER_ERR_UNKNOWN;
    }

    static LV2_Worker_Status respond(LV2_Worker_Respond_Handle handle, std::uint32_t size, const void* data) noexcept
    {
        auto& a = *static_cast<Adapter*>(handle);
        const auto result = enqueue(a.work_->responses, size, data);
        if (result == LV2_WORKER_SUCCESS && a.host_.request_process != nullptr)
            a.host_.request_process(&a.host_);
        return result;
    }

    void workerLoop()
    {
        base::os::Poller poller;
        if (! poller.add(work_->ready.nativeHandle(), base::os::kReadable, 0))
            return;
        std::array<base::os::PollReady, 1> ready{};
        Packet packet;
        while (! work_->quit.load(std::memory_order_acquire))
        {
            while (! work_->quit.load(std::memory_order_relaxed) && work_->jobs.pop(packet))
                worker_->work(instance_, respond, this, packet.size, packet.data.data());
            if (work_->quit.load(std::memory_order_acquire) || poller.wait(ready, -1) < 0)
                return;
            work_->ready.consume();
        }
    }

    void notifyStateChanged() noexcept
    {
        if (! pendingDirty_.exchange(true, std::memory_order_release))
            host_.request_callback(&host_);
    }

    void onMainThread() noexcept
    {
        if (pendingDirty_.exchange(false, std::memory_order_acquire))
            if (const auto* state = static_cast<const clap_host_state_t*>(host_.get_extension(&host_, CLAP_EXT_STATE)))
                state->mark_dirty(&host_);
    }

    bool hasStateChanged(const RuntimePort& port) const noexcept
    {
        const auto* bytes = reinterpret_cast<const std::byte*>(port.atom.get());
        LV2_Atom atom{};
        std::memcpy(&atom, bytes, sizeof(atom));
        if (atom.type != sequence_ || atom.size < sizeof(LV2_Atom_Sequence_Body) ||
            atom.size > kAtomBytes - sizeof(atom))
            return false;

        const auto* at = bytes + sizeof(LV2_Atom_Sequence);
        const auto* end = bytes + sizeof(atom) + atom.size;
        while (end - at >= static_cast<std::ptrdiff_t>(sizeof(LV2_Atom_Event)))
        {
            LV2_Atom_Event event{};
            std::memcpy(&event, at, sizeof(event));
            at += sizeof(event);
            if (event.body.size > static_cast<std::size_t>(end - at))
                break;
            const auto padded = (event.body.size + 7u) & ~7u;
            if (padded > static_cast<std::size_t>(end - at))
                break;
            if (event.body.type == object_ && event.body.size >= sizeof(LV2_Atom_Object_Body))
            {
                LV2_Atom_Object_Body object{};
                std::memcpy(&object, at, sizeof(object));
                if (object.otype == stateChanged_)
                    return true;
            }
            at += padded;
        }
        return false;
    }

    static void append(LV2_Atom_Sequence& seq, std::uint32_t frame, LV2_URID type, const void* data,
                       std::uint32_t bytes) noexcept
    {
        const std::uint32_t padded = (bytes + 7u) & ~7u;
        auto* write = reinterpret_cast<std::byte*>(&seq) + sizeof(LV2_Atom) + seq.atom.size;
        if (sizeof(LV2_Atom) + seq.atom.size + sizeof(LV2_Atom_Event) + padded > kAtomBytes)
            return;
        const LV2_Atom_Event event{{static_cast<std::int64_t>(frame)}, {bytes, type}};
        std::memcpy(write, &event, sizeof(event));
        std::memcpy(write + sizeof(event), data, bytes);
        std::memset(write + sizeof(event) + bytes, 0, padded - bytes);
        seq.atom.size += static_cast<std::uint32_t>(sizeof(event)) + padded;
    }

    void sendPosition(LV2_Atom_Sequence& seq, const clap_process_t& block) const noexcept
    {
        if (block.transport == nullptr)
            return;
        const auto& t = *block.transport;
        const bool hasBeats = (t.flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0;
        const bool hasMeter = (t.flags & CLAP_TRANSPORT_HAS_TIME_SIGNATURE) != 0 && t.tsig_denom > 0;
        const float speed = (t.flags & CLAP_TRANSPORT_IS_PLAYING) != 0 ? 1.0f : 0.0f;
        const float barBeat = hasBeats ? static_cast<float>(static_cast<double>(t.song_pos_beats - t.bar_start) /
                                                            static_cast<double>(CLAP_BEATTIME_FACTOR))
                                       : 0.0f;
        const bool hasSeconds = (t.flags & CLAP_TRANSPORT_HAS_SECONDS_TIMELINE) != 0;
        const double songFrame = hasSeconds ? std::round(static_cast<double>(t.song_pos_seconds) * sampleRate_ /
                                                         static_cast<double>(CLAP_SECTIME_FACTOR))
                                            : 0.0;
        const bool hasFrame = hasSeconds && songFrame >= -0x1p63 && songFrame < 0x1p63;
        const struct
        {
            LV2_Atom_Object_Body header;
            Property<std::int64_t> bar;
            Property<float> speed, bpm, barBeat, beatsPerBar;
            Property<std::int32_t> beatUnit;
            Property<std::int64_t> frame;
        } position{{0, position_},
                   {bar_, long_, hasBeats ? t.bar_number : 0},
                   {speed_, float_, speed},
                   {bpm_, float_, (t.flags & CLAP_TRANSPORT_HAS_TEMPO) != 0 ? static_cast<float>(t.tempo) : 120.0f},
                   {barBeat_, float_, barBeat},
                   {beatsPerBar_, float_, hasMeter ? static_cast<float>(t.tsig_num) : 4.0f},
                   {beatUnit_, int_, hasMeter ? t.tsig_denom : 4},
                   {frame_, long_, hasFrame ? static_cast<std::int64_t>(songFrame) : 0}};
        append(seq, 0, object_, &position, hasFrame ? sizeof(position) : offsetof(decltype(position), frame));
    }

    std::size_t findParam(clap_id id) const noexcept
    {
        const auto found = std::lower_bound(params_.begin(), params_.end(), id,
                                            [&](std::size_t i, clap_id key) { return desc_.ports[i].index < key; });
        return found != params_.end() && desc_.ports[*found].index == id ? *found : desc_.ports.size();
    }

    struct StateCapture
    {
        const Urids& urids;
        Properties& properties;
        std::size_t bytes = 0;
        bool valid = true;
    };

    static LV2_State_Status storeProperty(LV2_State_Handle handle, std::uint32_t key, const void* data,
                                          std::size_t size, std::uint32_t type, std::uint32_t flags) noexcept
    {
        auto& capture = *static_cast<StateCapture*>(handle);
        const char* keyUri = capture.urids.unmap(key);
        const char* typeUri = capture.urids.unmap(type);
        if ((flags & kStateFlags) != kStateFlags || keyUri == nullptr || typeUri == nullptr ||
            std::string_view(typeUri) == LV2_ATOM__Path || data == nullptr || size == 0)
        {
            capture.valid = false;
            return LV2_STATE_ERR_BAD_TYPE;
        }
        if (size > kStateBytes / 2)
        {
            capture.valid = false;
            return LV2_STATE_ERR_NO_SPACE;
        }
        const auto total = size + std::strlen(keyUri) + std::strlen(typeUri) + 12;
        if (total > kStateBytes / 2 - capture.bytes)
        {
            capture.valid = false;
            return LV2_STATE_ERR_NO_SPACE;
        }
        try
        {
            const auto* start = static_cast<const std::byte*>(data);
            capture.properties.insert_or_assign(keyUri,
                                                StateProperty{typeUri, std::vector<std::byte>(start, start + size)});
            capture.bytes += total;
            return LV2_STATE_SUCCESS;
        }
        catch (...)
        {
            capture.valid = false;
            return LV2_STATE_ERR_NO_SPACE;
        }
    }

    bool save(const clap_ostream_t& stream) const
    {
        State copy;
        for (const auto i : params_)
            copy.controls.emplace(desc_.ports[i].symbol, ports_[i].value.load(std::memory_order_relaxed));
        if (instance_ != nullptr && state_ != nullptr)
        {
            auto features = lv2Features_;
            features[kWorkerFeatureIndex] = nullptr; // save may overlap run, which owns the Worker queue's producer
            StateCapture capture{urids_, copy.properties};
            if (state_->save(instance_, storeProperty, &capture, kStateFlags, features.data()) != LV2_STATE_SUCCESS ||
                ! capture.valid)
                return false;
        }
        else
            copy.properties = pending_;
        return writeState(stream, copy);
    }

    bool load(const clap_istream_t& stream)
    {
        State copy;
        if (active_ || ! readState(stream, copy) || (state_ == nullptr && ! copy.properties.empty()))
            return false;
        if (! copy.legacyControls.empty())
        {
            std::vector<clap::ParamValue> values;
            if (! clap::decodeParamsState(copy.legacyControls, values))
                return false;
            for (const auto& param : values)
                setParam(param.id, param.value);
        }
        else
            for (const auto i : params_)
                if (const auto found = copy.controls.find(desc_.ports[i].symbol); found != copy.controls.end())
                    setParam(desc_.ports[i].index, static_cast<double>(found->second));
        pending_ = std::move(copy.properties);
        havePendingState_ = true;
        return true;
    }

    bool restoreProperties()
    {
        struct Entry
        {
            const StateProperty* prop;
            LV2_URID type;
        };
        std::map<LV2_URID, Entry> entries;
        for (const auto& [key, prop] : pending_)
        {
            const auto k = urids_.map(key);
            const auto type = urids_.map(prop.type);
            if (k == 0 || type == 0 || prop.type == LV2_ATOM__Path)
                return false;
            entries.emplace(k, Entry{&prop, type});
        }
        const auto retrieve = [](LV2_State_Handle handle, std::uint32_t key, std::size_t* size, std::uint32_t* type,
                                 std::uint32_t* flags) -> const void*
        {
            const auto& saved = *static_cast<const std::map<LV2_URID, Entry>*>(handle);
            const auto found = saved.find(key);
            if (found == saved.end())
                return nullptr;
            if (size != nullptr)
                *size = found->second.prop->bytes.size();
            if (type != nullptr)
                *type = found->second.type;
            if (flags != nullptr)
                *flags = kStateFlags;
            return found->second.prop->bytes.data();
        };
        // Restore runs before activation with no audio or Worker thread running.
        auto features = lv2Features_;
        features[kWorkerFeatureIndex] = worker_ != nullptr ? &restoreWorkerFeature_ : nullptr;
        return state_->restore(instance_, retrieve, &entries, kStateFlags, features.data()) == LV2_STATE_SUCCESS;
    }

    void setParam(clap_id id, double v) noexcept
    {
        const auto i = findParam(id);
        if (i == desc_.ports.size() || ! std::isfinite(v))
            return;
        const auto& meta = desc_.ports[i];
        const auto value =
            static_cast<float>(std::clamp(v, static_cast<double>(meta.minimum), static_cast<double>(meta.maximum)));
        ports_[i].control = meta.stepped ? std::round(value) : value;
        ports_[i].value.store(ports_[i].control, std::memory_order_relaxed);
    }

    void edit(const clap_event_header_t& header) noexcept
    {
        if (header.space_id != CLAP_CORE_EVENT_SPACE_ID || header.type != CLAP_EVENT_PARAM_VALUE ||
            header.size < sizeof(clap_event_param_value_t))
            return;
        const auto* event = static_cast<const clap_event_param_value_t*>(static_cast<const void*>(&header));
        setParam(event->param_id, event->value);
    }

    void fillAtom(std::size_t i, const clap_process_t& block) noexcept
    {
        const auto& meta = desc_.ports[i];
        auto& seq = *reinterpret_cast<LV2_Atom_Sequence*>(ports_[i].atom.get());
        if (! meta.input)
        {
            seq.atom = {kAtomBytes - sizeof(LV2_Atom), chunk_}; // capacity for a plug-in's atom forge
            return;
        }
        seq = {{sizeof(LV2_Atom_Sequence_Body), sequence_}, {0, 0}};
        if (meta.time)
            sendPosition(seq, block);
        if (! meta.midi)
            return;
        if (panic_)
            for (std::uint8_t channel = 0; channel < base::kMidiChannels; ++channel)
            {
                const std::uint8_t clear[] = {static_cast<std::uint8_t>(0xb0u + channel), 120, 0};
                append(seq, 0, midi_, clear, sizeof(clear));
            }
        if (const auto* events = block.in_events)
            for (std::uint32_t j = 0, count = events->size(events); j < count; ++j)
                if (const auto* h = events->get(events, j);
                    h != nullptr && h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_MIDI &&
                    h->time < block.frames_count && h->size >= sizeof(clap_event_midi_t))
                {
                    const auto* m = static_cast<const clap_event_midi_t*>(static_cast<const void*>(h));
                    const auto status = m->data[0] & 0xf0u;
                    append(seq, h->time, midi_, m->data, status == 0xc0u || status == 0xd0u ? 2u : 3u);
                }
    }

    clap_process_status process(const clap_process_t& block) noexcept
    {
        if (instance_ == nullptr || block.frames_count > static_cast<std::uint32_t>(max_))
            return CLAP_PROCESS_ERROR;
        if (const auto* in = block.in_events)
            for (std::uint32_t j = 0, count = in->size(in); j < count; ++j)
                if (const auto* h = in->get(in, j))
                    edit(*h); // LV2 control ports are block-rate.
        if (work_ && worker_->work_response != nullptr)
        {
            Packet packet;
            for (int i = 0; i < 64 && work_->responses.pop(packet); ++i)
                if (worker_->work_response(instance_, packet.size, packet.data.data()) == LV2_WORKER_SUCCESS)
                    notifyStateChanged();
        }
        for (std::size_t i = 0; i < input_.size(); ++i)
        {
            auto& dest = ports_[input_[i]].audio;
            const auto* src = block.audio_inputs_count > 0 && i < block.audio_inputs[0].channel_count
                                  ? block.audio_inputs[0].data32[i]
                                  : nullptr;
            if (src != nullptr)
                std::copy_n(src, block.frames_count, dest.data());
            else
                std::fill_n(dest.data(), block.frames_count, 0.0f);
        }
        for (std::size_t i = 0; i < desc_.ports.size(); ++i)
            if (desc_.ports[i].type == PortType::Sequence)
                fillAtom(i, block);
        panic_ = false;
        lv2_.run(instance_, block.frames_count);
        if (worker_ != nullptr && worker_->end_run != nullptr)
            worker_->end_run(instance_);
        if (! offline_)
            for (std::size_t i = 0; i < desc_.ports.size(); ++i)
                if (desc_.ports[i].type == PortType::Sequence && ! desc_.ports[i].input && hasStateChanged(ports_[i]))
                {
                    notifyStateChanged();
                    break;
                }
        if (block.audio_outputs_count > 0)
            for (std::size_t i = 0; i < output_.size() && i < block.audio_outputs[0].channel_count; ++i)
                std::copy_n(ports_[output_[i]].audio.data(), block.frames_count, block.audio_outputs[0].data32[i]);
        return CLAP_PROCESS_CONTINUE;
    }

    static const void* extension(const clap_plugin_t* plugin, const char* extensionId)
    {
        static const clap_plugin_audio_ports_t audio{
            [](const clap_plugin_t* p, bool in) -> std::uint32_t
            { return (in ? self(p).input_ : self(p).output_).empty() ? 0u : 1u; },
            [](const clap_plugin_t* p, std::uint32_t i, bool in, clap_audio_port_info_t* out)
            {
                const auto channels = (in ? self(p).input_ : self(p).output_).size();
                if (i != 0 || channels == 0)
                    return false;
                *out = {};
                out->id = 0;
                out->flags = CLAP_AUDIO_PORT_IS_MAIN;
                out->channel_count = static_cast<std::uint32_t>(channels);
                out->port_type = channels == 1 ? CLAP_PORT_MONO : CLAP_PORT_STEREO;
                out->in_place_pair = CLAP_INVALID_ID;
                return true;
            }};
        static const clap_plugin_note_ports_t notes{
            [](const clap_plugin_t* p, bool in) -> std::uint32_t { return in && self(p).desc_.notes ? 1u : 0u; },
            [](const clap_plugin_t* p, std::uint32_t i, bool in, clap_note_port_info_t* out)
            {
                if (i != 0 || ! in || ! self(p).desc_.notes)
                    return false;
                *out = {};
                out->supported_dialects = out->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
                return true;
            }};
        static const clap_plugin_params_t params{
            [](const clap_plugin_t* p) { return static_cast<std::uint32_t>(self(p).params_.size()); },
            [](const clap_plugin_t* p, std::uint32_t i, clap_param_info_t* out)
            {
                auto& a = self(p);
                if (i >= a.params_.size())
                    return false;
                const auto& port = a.desc_.ports[a.params_[i]];
                *out = {};
                out->id = port.index;
                out->flags = CLAP_PARAM_IS_AUTOMATABLE;
                if (port.stepped)
                    out->flags |= CLAP_PARAM_IS_STEPPED;
                std::snprintf(out->name, sizeof(out->name), "%s", port.name.c_str());
                out->min_value = static_cast<double>(port.minimum);
                out->max_value = static_cast<double>(port.maximum);
                out->default_value = static_cast<double>(port.initial);
                return true;
            },
            [](const clap_plugin_t* p, clap_id id, double* value)
            {
                auto& a = self(p);
                const auto i = a.findParam(id);
                if (i == a.desc_.ports.size())
                    return false;
                *value = static_cast<double>(a.ports_[i].value.load(std::memory_order_relaxed));
                return true;
            },
            [](const clap_plugin_t*, clap_id, double v, char* out, std::uint32_t size)
            { return size > 0 && std::snprintf(out, size, "%.5g", v) >= 0; },
            nullptr,
            [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*)
            {
                for (std::uint32_t i = 0, count = in->size(in); i < count; ++i)
                    if (const auto* h = in->get(in, i))
                        self(p).edit(*h);
            }};
        static const clap_plugin_render_t render{[](const clap_plugin_t*) { return false; },
                                                 [](const clap_plugin_t* p, clap_plugin_render_mode mode)
                                                 {
                                                     auto& a = self(p);
                                                     if (a.active_)
                                                         return false;
                                                     a.offline_ = mode == CLAP_RENDER_OFFLINE;
                                                     return true;
                                                 }};
        static const clap_plugin_state_t state{[](const clap_plugin_t* p, const clap_ostream_t* stream)
                                               {
                                                   try
                                                   {
                                                       return self(p).save(*stream);
                                                   }
                                                   catch (...)
                                                   {
                                                       return false;
                                                   }
                                               },
                                               [](const clap_plugin_t* p, const clap_istream_t* stream)
                                               {
                                                   try
                                                   {
                                                       return self(p).load(*stream);
                                                   }
                                                   catch (...)
                                                   {
                                                       return false;
                                                   }
                                               }};
        if (std::strcmp(extensionId, CLAP_EXT_STATE) == 0)
            return &state;
        if (std::strcmp(extensionId, CLAP_EXT_AUDIO_PORTS) == 0)
            return &audio;
        if (std::strcmp(extensionId, CLAP_EXT_NOTE_PORTS) == 0)
            return &notes;
        if (std::strcmp(extensionId, CLAP_EXT_PARAMS) == 0)
            return &params;
        if (std::strcmp(extensionId, CLAP_EXT_RENDER) == 0 && self(plugin).desc_.worker)
            return &render;
        return nullptr;
    }

    Description desc_;
    base::os::DynLib lib_;
    const LV2_Descriptor& lv2_;
    const clap_host_t& host_;
    std::string id_, bundlePath_;
    std::array<const char*, 3> features_{};
    clap_plugin_descriptor_t clapDesc_{};
    clap_plugin_t clap_{};
    std::unique_ptr<RuntimePort[]> ports_;
    std::vector<std::size_t> input_, output_, params_;
    LV2_Handle instance_ = nullptr;
    const LV2_Worker_Interface* worker_ = nullptr;
    const LV2_State_Interface* state_ = nullptr;
    Properties pending_;
    bool havePendingState_ = false;
    std::atomic<bool> pendingDirty_{false};
    std::unique_ptr<Work> work_;
    Urids urids_;
    LV2_URID_Map map_{this, [](LV2_URID_Map_Handle h, const char* uri)
                      {
                          try
                          {
                              return uri != nullptr ? static_cast<Adapter*>(h)->urids_.map(uri) : 0u;
                          }
                          catch (...)
                          {
                              return 0u;
                          }
                      }};
    LV2_URID_Unmap unmap_{this, [](LV2_URID_Unmap_Handle h, LV2_URID id)
                          { return static_cast<Adapter*>(h)->urids_.unmap(id); }};
    LV2_Worker_Schedule schedule_{this, [](LV2_Worker_Schedule_Handle h, std::uint32_t size, const void* data)
                                  { return static_cast<Adapter*>(h)->schedule(size, data); }};
    LV2_Worker_Schedule restoreSchedule_{this, [](LV2_Worker_Schedule_Handle h, std::uint32_t size, const void* data)
                                         {
                                             auto& a = *static_cast<Adapter*>(h);
                                             return a.worker_->work(a.instance_, respondImmediately, &a, size, data);
                                         }};
    std::array<LV2_Options_Option, 5> opts_{};
    const LV2_Feature mapFeature_{LV2_URID__map, &map_};
    const LV2_Feature unmapFeature_{LV2_URID__unmap, &unmap_};
    const LV2_Feature blockFeature_{LV2_BUF_SIZE__boundedBlockLength, nullptr};
    const LV2_Feature optionsFeature_{LV2_OPTIONS__options, opts_.data()};
    const LV2_Feature workerFeature_{LV2_WORKER__schedule, &schedule_};
    const LV2_Feature restoreWorkerFeature_{LV2_WORKER__schedule, &restoreSchedule_};
    static constexpr std::size_t kWorkerFeatureIndex = 4;
    std::array<const LV2_Feature*, kWorkerFeatureIndex + 2> lv2Features_{};
    double sampleRate_ = 0;
    int min_ = 1, max_ = base::kBlockFrames;
    const int atomSize_ = kAtomBytes;
    LV2_URID sequence_, chunk_, midi_, object_, float_, int_, long_;
    LV2_URID stateChanged_, position_, frame_, bpm_, speed_, bar_, barBeat_, beatUnit_, beatsPerBar_;
    bool active_ = false, offline_ = false, panic_ = false;
};
} // namespace

base::Result<AdaptedPlugin> create(const std::string& bundle, const std::string& id, const clap_host_t& host)
{
    using R = base::Result<AdaptedPlugin>;
    auto parsed = readBundle(bundle);
    if (! parsed)
        return parsed.error();
    auto& plugins = parsed.value();
    const auto it = std::find_if(plugins.begin(), plugins.end(), [&](const Description& d) { return d.id() == id; });
    if (it == plugins.end())
        return R::failure("The plug-in is not in this LV2 bundle", id);
    if (auto result = check(*it); ! result)
        return result.error();
    auto lib = base::os::DynLib::open(it->binary);
    if (! lib)
        return lib.error();
    const auto enumerate = lib.value().function<LV2_Descriptor_Function>("lv2_descriptor");
    if (enumerate != nullptr && base::os::currentMemoryLocked())
    {
        // As for a CLAP library (DsoRegistry::acquire): a library opened after start-up is not locked by mlockall.
        // Each instance opens the library again; locking pages already locked changes nothing.
        const auto locked = base::os::lockModuleMemory(lib.value().symbol("lv2_descriptor"));
        if (locked)
            APP_LOG_INFO("lv2", "%s: locked %zu KiB", it->binary.c_str(), locked.lockedBytes / 1024);
        else
            APP_LOG_WARN("lv2", "%s: locked %zu KiB, %zu KiB refused (%s)", it->binary.c_str(),
                         locked.lockedBytes / 1024, locked.refusedBytes / 1024,
                         locked.found ? std::strerror(locked.error) : "library not found");
    }
    if (enumerate != nullptr)
        for (std::uint32_t i = 0; i < 1024; ++i)
        {
            const auto* descriptor = enumerate(i);
            if (descriptor == nullptr)
                break;
            if (descriptor->URI != nullptr && it->uri == descriptor->URI && descriptor->instantiate != nullptr &&
                descriptor->connect_port != nullptr && descriptor->run != nullptr && descriptor->cleanup != nullptr)
            {
                const bool receivesTransport = std::any_of(it->ports.begin(), it->ports.end(), [](const Port& p) {
                    return p.input && p.type == PortType::Sequence && p.time;
                });
                auto* adapter = new Adapter(std::move(*it), std::move(lib.value()), *descriptor, host);
                return AdaptedPlugin{adapter->plugin(), receivesTransport, &adapter->description()};
            }
        }
    return R::failure("Could not load the LV2 descriptor", id);
}
} // namespace plugin::lv2
