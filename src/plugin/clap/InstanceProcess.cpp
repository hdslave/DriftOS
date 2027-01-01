// Instance: the audio side (plan §10.2) — notes into the block's event list, start / stop processing on demand, the
// transport, the port buffers, the plug-in's output events, the sleep rules and the detach handshake of a restart.
// Real-time: no allocation, no lock, no system call (the buffers were sized by activate()).
#include "plugin/clap/Instance.h"

#include "base/os/Fpu.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"

#include <clap/ext/params.h>
#include <clap/ext/tail.h>
#include <clap/process.h>
#include <sixteen/track-input.h>
#include <sixteen/transpose.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

namespace plugin::clap
{
namespace
{
clap_event_transport_t transportOf(const engine::BlockContext& ctx) noexcept
{
    clap_event_transport_t t {};
    t.header.size = sizeof(clap_event_transport_t);
    t.header.time = 0;
    t.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    t.header.type = CLAP_EVENT_TRANSPORT;
    t.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
              (ctx.playing ? static_cast<std::uint32_t>(CLAP_TRANSPORT_IS_PLAYING) : 0u);
    // A plug-in may divide by the tempo and index by the position: always finite, the tempo above 0 (sp16plugins 5).
    const double ppq = std::isfinite(ctx.ppqStart) ? ctx.ppqStart : 0.0;
    t.tempo = std::isfinite(ctx.bpm) && ctx.bpm > 0.0 ? ctx.bpm : 120.0;
    t.song_pos_beats = static_cast<clap_beattime>(std::llround(ppq * static_cast<double>(CLAP_BEATTIME_FACTOR)));
    t.bar_number = static_cast<std::int32_t>(std::floor(ppq * 0.25));
    t.bar_start = static_cast<clap_beattime>(static_cast<std::int64_t>(t.bar_number) * 4 * CLAP_BEATTIME_FACTOR);
    t.tsig_num = 4;
    t.tsig_denom = 4;
    return t;
}

// A call into a plug-in on the audio side. One in CLAP's offline render mode may allocate there (clap/ext/render.h: no
// real-time constraint), so APP_RT_CHECKS' allocation check is lifted for that call only; the host's code around it is
// still checked.
template <class Call> decltype(auto) call(bool offline, Call&& c) noexcept
{
    const base::os::KeepFpuMode keepMode;
    if (! offline)
        return c();
    base::rt::ScopedAllowAllocation offlineCall;
    return c();
}

bool silent(const float* p, int n) noexcept
{
    if (p == nullptr)
        return true;
    for (int i = 0; i < n; ++i)
        if (std::fabs(p[i]) > Instance::kQuiet)
            return false;
    return true;
}
} // namespace

void Instance::heldOn(std::int32_t noteId) noexcept
{
    if (held_ < static_cast<int>(heldIds_.size()))
        heldIds_[static_cast<std::size_t>(held_++)] = noteId;
    else
        ++heldMore_;
}

void Instance::heldOff(std::int32_t noteId) noexcept
{
    for (int k = 0; k < held_; ++k)
        if (heldIds_[static_cast<std::size_t>(k)] == noteId)
        {
            heldIds_[static_cast<std::size_t>(k)] = heldIds_[static_cast<std::size_t>(--held_)];
            return;
        }
    if (heldMore_ > 0)
        --heldMore_;
}

void Instance::oweRelease(engine::notes::NoteEvent e) noexcept
{
    e.frame = 0;
    const bool every = e.kind == engine::notes::NoteKind::AllOff ||
                       (e.kind == engine::notes::NoteKind::Choke && e.noteId <= engine::notes::kNoNote);
    if (every || owedCount_ == owed_.size())
    {
        // One release of every note stands for the others, a choke when one of them was.
        bool choke = e.kind == engine::notes::NoteKind::Choke;
        for (std::uint32_t k = 0; k < owedCount_; ++k)
            choke = choke || owed_[k].kind == engine::notes::NoteKind::Choke;
        e = {};
        e.kind = choke ? engine::notes::NoteKind::Choke : engine::notes::NoteKind::AllOff;
        heldNone();
        owedCount_ = 0;
    }
    owed_[owedCount_++] = e;
}

void Instance::pushNote(const engine::notes::NoteEvent& e) noexcept
{
    using engine::notes::NoteKind;
    if (audio_.load(std::memory_order_acquire) == Detached)
    {
        ++droppedNotes_;
        return;
    }
    // A release of nothing: the plug-in sleeps (it stops only with no note held) and nothing is queued for it, so
    // an Off / Choke / AllOff (a scene switch, transport stop) is not worth waking it for.
    const bool release = e.kind == NoteKind::Off || e.kind == NoteKind::Choke || e.kind == NoteKind::AllOff;
    if (release && notesHeld() == 0 && events_.size() == 0 && ! processing_.load(std::memory_order_relaxed))
        return;
    switch (e.kind)
    {
        case NoteKind::On:
            heldOn(e.noteId);
            ++voices_;
            noteEnded_ = false;
            releasedAndQuiet_.store(false, std::memory_order_release);
            break;
        case NoteKind::Off: heldOff(e.noteId); break;
        case NoteKind::Choke:
            if (e.noteId > engine::notes::kNoNote)
                heldOff(e.noteId);
            else
                heldNone();
            break;
        case NoteKind::AllOff: heldNone(); break;
        default: break;
    }
    const bool channelMsg = e.kind == NoteKind::Bend || e.kind == NoteKind::Pressure || e.kind == NoteKind::Cc
                            || e.kind == NoteKind::PolyPressure || e.kind == NoteKind::Program;
    const NoteDialect d = channelMsg && midiToo_ ? NoteDialect::Midi : dialect_;
    if (! pushNote_(e, d))
    {
        ++droppedNotes_;
        if (d == NoteDialect::None || events_.size() < InputEvents::kCapacity)
            return; // it takes no such event
        // The block's list is full. Every note that began still ends (sp16plugins 4.7): the release opens the next
        // block. A note-on left out never began.
        if (release)
            oweRelease(e);
        else if (e.kind == NoteKind::On)
        {
            heldOff(e.noteId);
            --voices_;
        }
    }
    else if (channelMsg && e.source == engine::notes::NoteSource::Midi)
        liveControls_.fetch_add(1, std::memory_order_relaxed); // before process() reports what it moved
}

bool Instance::rtParam(clap_id id, RtParamView& out) const noexcept
{
    ScopedAudioCall callGuard(inAudioCall_);
    if (audio_.load(std::memory_order_seq_cst) == Detached)
        return false;
    const ParamSnapshot* const s = snapshotPub_.load(std::memory_order_seq_cst);
    if (s == nullptr)
        return false;
    const auto it = std::lower_bound(s->entries.begin(), s->entries.end(), id,
                                     [](const ParamSnapshot::Entry& e, clap_id key) noexcept { return e.id < key; });
    if (it == s->entries.end() || it->id != id)
        return false;
    out = {it->id, it->cookie};
    return true;
}

bool Instance::clipActive(clap_id id) const noexcept
{
    for (unsigned i = 0; i < motionCount_; ++i)
        if (motionHeld_[i].id == id)
            return ! motionHeld_[i].parked;
    for (unsigned i = 0; i < offsetsCount_; ++i)
        if (liveOffsets_[i].id == id)
            return true;
    for (unsigned i = 0; i < clipCount_; ++i)
        if (clipHeld_[i].id == id)
            return true;
    return false;
}

bool Instance::playerGesture(const OutputEvents::Param& p) noexcept
{
    if (p.kind == OutputEvents::Param::Value)
        return false;
    const auto* snap = snapshotPub_.load(std::memory_order_seq_cst);
    const auto* e = snap ? snap->find(p.id) : nullptr;
    if (! e || ! e->writable || renderOffline_) // (nobody touches a render's own instance)
        return true;
    const auto gesture = e->base->gesture.load(std::memory_order_relaxed);
    const bool held = (gesture & 1u) != 0;
    if (p.kind == OutputEvents::Param::End)
    {
        if (held)
        {
            e->base->gesture.store(gesture + 1, std::memory_order_release);
            gestureChanges_.fetch_add(1, std::memory_order_release);
        }
        return true;
    }
    // What automation held of it lets go where it is. The parked entry gives the own value back once the player lets
    // go, unless a lane plays it then.
    const bool automated = clipActive(p.id);
    for (unsigned i = 0; i < clipCount_; ++i)
        if (clipHeld_[i].id == p.id)
        {
            clipHeld_[i] = clipHeld_[--clipCount_];
            break;
        }
    for (unsigned i = 0; i < offsetsCount_; ++i)
        if (liveOffsets_[i].id == p.id)
        {
            liveOffsets_[i] = liveOffsets_[--offsetsCount_];
            break;
        }
    if (auto* m = motionOf(p.id))
        m->parked = m->due = true;
    else if (automated && motionCount_ < motionHeld_.size())
        motionHeld_[motionCount_++] = {p.id, 0.0, false, true, true};
    e->base->active.store(false, std::memory_order_release);
    e->base->gesture.store(gesture + (held ? 2u : 1u), std::memory_order_release);
    gestureChanges_.fetch_add(1, std::memory_order_release);
    return true;
}

Instance::HeldMotion* Instance::motionOf(clap_id id) noexcept
{
    for (unsigned i = 0; i < motionCount_; ++i)
        if (motionHeld_[i].id == id)
            return &motionHeld_[i];
    return nullptr;
}

void Instance::syncClips(const base::ClipBlock& block, int insert) noexcept
{
    // The last block's values still wait: the plug-in was not run (an insert that sleeps on silence).
    const bool waiting = clipSynced_ && events_.size() != 0;
    clipSynced_ = true;
    const bool modulation = ! block.offsets.empty() || offsetsCount_;
    const bool motion = ! block.motion.empty() || motionCount_;
    if (! modulation && ! motion && ! clipCount_ && block.count == 0)
        return;
    const bool steady = block.revision && block.revision == clipRevision_ && ! block.reset && ! block.count;
    if (! modulation && ! motion && steady)
        return; // No step edge or edit. No lane scans on steady audio blocks.
    ScopedAudioCall guard(inAudioCall_);
    const auto audio = audio_.load(std::memory_order_seq_cst);
    if (audio == Detached)
        return;
    const auto* snap = snapshotPub_.load(std::memory_order_seq_cst);
    if (! snap)
        return;
    using Lane = base::PluginLane;
    clipRevision_ = block.revision;
    const auto point = [](const Lane& lane, int step) noexcept -> const Lane::Point* {
        const auto i = std::lower_bound(lane.points.begin(), lane.points.end(), step,
                                      [](const auto& p, int s) noexcept { return p.step < s; });
        return i != lane.points.end() && i->step == step ? &*i : nullptr;
    };
    const auto resolve = [&](const Lane& lane) noexcept -> const ParamSnapshot::Entry* {
        if (lane.insert != insert || lane.pluginId != info_.id)
            return nullptr;
        const auto* e = snap->find(lane.paramId);
        if (lv2Description_)
        {
            if (lane.symbol.empty())
                return nullptr;
            e = nullptr;
            for (const auto& candidate : snap->entries)
                if (candidate.symbol == lane.symbol)
                {
                    e = &candidate;
                    break;
                }
        }
        else if (! lane.symbol.empty())
            return nullptr;
        return e && e->writable && e->low == lane.low && e->high == lane.high && e->stepped == lane.stepped
                   ? e : nullptr;
    };
    using Entry = ParamSnapshot::Entry;
    // Publish the ticket before dropping active. A main-thread read in this gap still sees
    // the plug-in's previous block, even if several layers let go of this control together.
    const auto finish = [&](const Entry& e, bool held) noexcept {
        if (! held)
        {
            releasing_ = true;
            e.base->release.store(nextRelease_, std::memory_order_relaxed);
        }
        e.base->active.store(held, std::memory_order_release);
    };
    const auto send = [&](const Entry& e, std::uint32_t frame, double v) noexcept {
        if (! events_.paramValue(frame, e.id, v, e.cookie, true))
            return false;
        e.base->before.store(e.base->effective.load(std::memory_order_relaxed), std::memory_order_release);
        e.base->effective.store(v, std::memory_order_release);
        if (auto* m = motionOf(e.id))
            m->due = false;
        return true;
    };
    // The player holds it (sp16plugins 6.7): nothing here moves it. A block that detaches the plug-in still gives the
    // own values back.
    const auto player = [&](const Entry& e) noexcept { return audio != DetachRequested && e.base->touched(); };
    // What plays below the matrix: a motion lane, else the held step lock, else the own value (`held`: not that).
    const auto heldValue = [&](const Entry& e, bool& held) noexcept {
        held = true;
        if (const auto* m = motionOf(e.id); m && m->playing)
            return m->value;
        for (unsigned k = 0; k < clipCount_; ++k)
            if (clipHeld_[k].id == e.id)
                return clipHeld_[k].value;
        held = false;
        return e.base->value.load(std::memory_order_acquire);
    };
    const auto aimed = [&](const base::RouteTarget& target) noexcept -> const Entry* {
        if (target.insert != insert || target.plugin != snap->plugin)
            return nullptr;
        const auto* e = snap->find(target.id);
        if (lv2Description_ && target.symbol)
        {
            e = nullptr;
            for (const auto& candidate : snap->entries)
                if (candidate.port == target.symbol)
                {
                    e = &candidate;
                    break;
                }
        }
        else if (lv2Description_ || target.symbol)
            return nullptr;
        return e && e->writable && e->low == target.low && e->high == target.high ? e : nullptr;
    };
    const auto findOffset = [](const auto& items, unsigned count, clap_id id) noexcept -> const Offset* {
        for (unsigned j = 0; j < count; ++j)
            if (items[j].id == id)
                return &items[j];
        return nullptr;
    };
    if (motion)
    {
        const auto loads = loads_.load(std::memory_order_acquire);
        const bool loaded = std::exchange(loadsSeen_, loads) != loads; // the plug-in holds what was loaded
        for (unsigned i = 0; i < motionCount_; ++i)
        {
            motionHeld_[i].playing = false;
            motionHeld_[i].due = motionHeld_[i].due || loaded;
        }
        for (const auto& lane : block.motion)
        {
            const auto* e = aimed(lane.target);
            if (! e || e->stepped != lane.stepped || e->base->rest.load(std::memory_order_acquire) != 0)
                continue;
            auto* m = motionOf(e->id);
            if (! m)
            {
                if (motionCount_ == motionHeld_.size())
                    continue;
                m = &motionHeld_[motionCount_++];
                *m = {e->id, 0.0, false, player(*e), ! e->base->active.load(std::memory_order_relaxed)};
            }
            m->value = lane.value;
            m->playing = true;
        }
    }
    if (modulation)
    {
        std::array<Offset, base::kMatrixTargets> next {};
        unsigned count = 0;
        for (const auto& offset : block.offsets)
        {
            if (! std::isfinite(offset.amount) || offset.amount == 0 || count == next.size())
                continue;
            const auto* e = aimed(offset.target);
            if (e && ! e->stepped && ! player(*e))
                next[count++] = {e->id, static_cast<double>(offset.amount) * (e->high - e->low)};
        }
        // Releases have priority. Retain a failed release until the event list has room.
        unsigned kept = 0;
        for (unsigned j = 0; j < offsetsCount_; ++j)
        {
            const auto id = liveOffsets_[j].id;
            const auto* e = snap->find(id);
            if (! e || ! e->writable)
                continue;
            if (const auto* q = findOffset(next, count, id))
                liveOffsets_[kept++] = *q;
            else
            {
                bool held = false;
                if (! send(*e, 0, heldValue(*e, held)))
                    liveOffsets_[kept++] = {id, 0};
                else
                    finish(*e, held);
            }
        }
        offsetsCount_ = kept;
        for (unsigned j = 0; j < count; ++j)
        {
            const auto& q = next[j];
            const auto* e = snap->find(q.id);
            const bool active = findOffset(liveOffsets_, offsetsCount_, q.id) != nullptr;
            if (! e || (! active && offsetsCount_ == liveOffsets_.size()))
                continue;
            bool held = false;
            const double value = std::clamp(heldValue(*e, held) + q.delta, e->low, e->high);
            if ((! active || e->base->effective.load(std::memory_order_acquire) != value) && ! send(*e, 0, value))
                continue;
            if (! active)
            {
                e->base->played.store(true, std::memory_order_release);
                e->base->active.store(true, std::memory_order_release);
                liveOffsets_[offsetsCount_++] = q;
            }
        }
    }
    // The motion lanes: a value where it changed. A lane that no longer plays gives the held lock or the own value back,
    // and a full list keeps that for the next block.
    for (unsigned i = 0; i < motionCount_;)
    {
        auto& m = motionHeld_[i];
        const auto* e = snap->find(m.id);
        if (e && player(*e))
        {
            m.parked = m.due = true;
            ++i;
            continue;
        }
        m.parked = false;
        if (e && e->writable)
        {
            bool held = false;
            double v = heldValue(*e, held);
            const auto* offset = findOffset(liveOffsets_, offsetsCount_, e->id);
            if (offset)
                v = std::clamp(v + offset->delta, e->low, e->high);
            const bool due = m.due || e->base->effective.load(std::memory_order_relaxed) != v;
            const bool sent = ! due || (! (waiting && m.playing) && send(*e, 0, v));
            if (sent && m.playing)
            {
                e->base->played.store(true, std::memory_order_release);
                e->base->active.store(true, std::memory_order_release);
            }
            if (! sent || m.playing)
            {
                ++i;
                continue;
            }
            finish(*e, held || offset != nullptr);
        }
        m = motionHeld_[--motionCount_];
    }
    const auto writePoint = [&](const Entry& e, std::uint32_t frame, double v) noexcept {
        if (const auto* lane = motionOf(e.id); lane && lane->playing)
            return true; // the lane plays above the lock, which is held for when it stops
        if (const auto* m = findOffset(liveOffsets_, offsetsCount_, e.id))
            v = std::clamp(v + m->delta, e.low, e.high);
        return send(e, frame, v);
    };
    if (steady || (! clipCount_ && ! block.count))
        return; // Offsets may change every block. The underlying held point stays put until a step or edit.
    // Reconcile edits and removals before new values. A full list leaves a release pending for the next block.
    for (int n = -1; n < block.count; ++n)
    {
        const auto edge = n < 0 ? base::ClipBlock::Edge {-1, 0, false} : block.edges[static_cast<unsigned>(n)];
        const auto frame = static_cast<std::uint32_t>(edge.frame);
        for (unsigned i = 0; i < clipCount_;)
        {
            auto& held = clipHeld_[i];
            const auto* e = snap->find(held.id);
            const Lane::Point* keep = nullptr;
            if (e && ! (n < 0 && block.reset) && (n < 0 || held.latch))
                for (const auto& lane : block.lanes)
                    if (resolve(lane) == e)
                    {
                        keep = point(lane, held.step);
                        break;
                    }
            if (keep && (n < 0 || keep->latch))
            {
                if (keep->value != held.value && writePoint(*e, frame, keep->value))
                    held.value = keep->value;
                held.latch = keep->latch;
                ++i;
                continue;
            }
            if (e && e->writable && ! writePoint(*e, frame, e->base->value.load(std::memory_order_acquire)))
            {
                clipRevision_ = 0;
                ++i;
                continue;
            }
            if (const auto* lane = e ? motionOf(e->id) : nullptr;
                e && ! (lane && lane->playing) && ! findOffset(liveOffsets_, offsetsCount_, e->id))
                finish(*e, false);
            held = clipHeld_[--clipCount_];
        }
        if (! edge.play)
            continue;
        for (const auto& lane : block.lanes)
        {
            const auto* p = point(lane, edge.step);
            const auto* e = p ? resolve(lane) : nullptr;
            if (! e || player(*e))
                continue;
            unsigned i = 0;
            while (i < clipCount_ && clipHeld_[i].id != e->id)
                ++i;
            if (i == clipHeld_.size() || ! writePoint(*e, frame, p->value))
                continue;
            e->base->played.store(true, std::memory_order_release);
            e->base->active.store(true, std::memory_order_release);
            clipHeld_[i] = {e->id, p->step, p->value, p->latch};
            if (i == clipCount_)
                ++clipCount_;
        }
    }
}

bool Instance::automate(clap_id id, double value, int frame) noexcept
{
    if (audio_.load(std::memory_order_acquire) == Detached || ! std::isfinite(value))
        return false;
    RtParamView info {};
    const bool known = rtParam(id, info);
    const auto t = static_cast<std::uint32_t>(std::clamp(frame, 0, static_cast<int>(maxFrames_) - 1));
    if (! events_.paramValue(t, id, value, known ? info.cookie : nullptr))
        return false;
    report({OutputEvents::Param::Value, true, id, value});
    return true;
}

void Instance::report(const OutputEvents::Param& p) noexcept
{
    if (fromAudio_.push({p, delivered_.load(std::memory_order_relaxed)}))
        return;
    ++droppedFromAudio_; // full: the cache catches up on the next rescan
    rescanParams_.store(true, std::memory_order_release);
}

bool Instance::modulate(clap_id id, double amount, int frame) noexcept
{
    if (audio_.load(std::memory_order_acquire) == Detached || ! std::isfinite(amount))
        return false;
    RtParamView info {};
    const bool known = rtParam(id, info);
    const auto t = static_cast<std::uint32_t>(std::clamp(frame, 0, static_cast<int>(maxFrames_) - 1));
    return events_.paramMod(t, id, amount, known ? info.cookie : nullptr);
}

bool Instance::pushNote_(const engine::notes::NoteEvent& e, NoteDialect d) noexcept
{
    using engine::notes::NoteKind;
    const bool midi = d == NoteDialect::Midi;
    const bool all = e.kind == NoteKind::AllOff || (e.kind == NoteKind::Choke && e.noteId <= 0);
    if (midi && all && midiNoteChannels_ != 0)
    {
        bool sent = true;
        for (auto channels = midiNoteChannels_; channels != 0; channels &= channels - 1)
        {
            auto event = e;
            event.channel = static_cast<std::uint8_t>(std::countr_zero(channels));
            sent &= plugin::clap::pushNote(events_, d, notePort_, event, maxFrames_);
        }
        if (sent && e.kind == NoteKind::Choke)
            midiNoteChannels_ = 0;
        return sent;
    }
    const bool sent = plugin::clap::pushNote(events_, d, notePort_, e, maxFrames_);
    if (sent && midi && e.kind == NoteKind::On)
        midiNoteChannels_ |= std::uint32_t {1} << (e.channel & 15u);
    return sent;
}

bool Instance::startProcessing() noexcept
{
    if (plugin_->start_processing != nullptr && ! call(offline_, [this] { return plugin_->start_processing(plugin_); }))
    {
        startFailed_.store(true, std::memory_order_release); // not asked again until it is activated again
        return false;
    }
    releasedAndQuiet_.store(false, std::memory_order_release);
    processing_.store(true, std::memory_order_release);
    quietBlocks_ = 0;
    quietFrames_ = 0;
    return true;
}

bool Instance::warmUp(int blocks)
{
    // Main thread, not real-time: this runs before the engine is given the instance, so nothing else calls it.
    checkMain("warm-up");
    // Not an LV2 adapter: its Worker queues take their sides by thread (APP_RT_CHECKS), and the audio thread's pop of a
    // side this thread took would abort.
    if (blocks <= 0 || offline_ || lv2Description_ != nullptr || ! activated_ || restarting_ ||
        processing_.load(std::memory_order_acquire) || startFailed_.load(std::memory_order_acquire) ||
        events_.size() != 0)
        return false;
    std::uint8_t s = Idle;
    if (! audio_.compare_exchange_strong(s, Running, std::memory_order_acq_rel))
        return false;
    const void* audioBefore = audioToken_.exchange(base::rt::threadToken(), std::memory_order_acq_rel);
    // A request_process() of its own in these blocks (a local sequencer asks every block) does not wake it once it is
    // installed: it sleeps until a note, an edit or PLAY, as it would have without the warm-up.
    const bool requestedBefore = processRequested_.load(std::memory_order_acquire);
    const base::os::ScopedDenormalsOff dspMode; // as on the audio and DSP threads
    bool ran = false;
    if (startProcessing())
    {
        ran = true;
        sendTranspose();
        const std::uint32_t frames = maxFrames_;
        const clap_event_transport_t transport = transportOf({}); // stopped at the start of the song
        for (int k = 0; k < blocks; ++k)
        {
            for (auto& b : inBufs_)
            {
                b.constant_mask = (std::uint64_t {1} << b.channel_count) - 1;
                for (std::uint32_t c = 0; c < b.channel_count; ++c)
                    std::memset(b.data32[c], 0, frames * sizeof(float));
            }
            for (auto& b : outBufs_)
                b.constant_mask = 0;
            clap_process_t proc {};
            proc.steady_time = -1; // "not available": the engine's clock starts with the first real block
            proc.frames_count = frames;
            proc.transport = &transport;
            proc.audio_inputs = inBufs_.empty() ? nullptr : inBufs_.data();
            proc.audio_inputs_count = static_cast<std::uint32_t>(inBufs_.size());
            proc.audio_outputs = outBufs_.empty() ? nullptr : outBufs_.data();
            proc.audio_outputs_count = static_cast<std::uint32_t>(outBufs_.size());
            proc.in_events = events_.list();
            proc.out_events = out_.list();
            const clap_process_status st = call(offline_, [&] { return plugin_->process(plugin_, &proc); });
            for (std::uint32_t p = 0; p < out_.paramCount(); ++p)
            {
                fromAudio_.push({out_.param(p), delivered_.load(std::memory_order_relaxed)});
                if (out_.param(p).kind == OutputEvents::Param::Value)
                    pluginEdited_.store(true, std::memory_order_relaxed);
            }
            out_.clear();
            if (st == CLAP_PROCESS_ERROR)
                break; // not counted: the audio thread's blocks are the ones that count
        }
        for (auto& b : outBufs_) // what the audio thread's buffers hold when a port is not written: silence, as before
            for (std::uint32_t c = 0; c < b.channel_count; ++c)
                std::memset(b.data32[c], 0, frames * sizeof(float));
        stopProcessing(); // Running → Idle
    }
    else
    {
        startFailed_.store(false, std::memory_order_release); // the audio thread asks it again, as it would have
        letGo();
    }
    events_.clear();
    processRequested_.store(requestedBefore, std::memory_order_release);
    // The audio thread pushes the plug-in's reports from now on (APP_RT_CHECKS owns each queue side by its thread).
    fromAudio_.releaseOwnership();
    audioToken_.store(audioBefore, std::memory_order_release);
    return ran;
}

void Instance::replayGestureBegins(std::uint32_t room) noexcept
{
    while (gestureReplayAt_ < gestureReplaySize_ && events_.size() < room)
        events_.paramGesture(CLAP_EVENT_PARAM_GESTURE_BEGIN, 0, gestureReplay_[gestureReplayAt_++]);
}

void Instance::sendTranspose() noexcept
{
    const auto* ext = transposeExt_.load(std::memory_order_acquire);
    if (ext == nullptr || (! transposeUnsent_ && transposeSent_ == transpose_))
        return;
    checkAudio("set_transpose");
    call(offline_, [this, ext] { ext->set_transpose(plugin_, transpose_); });
    transposeSent_ = transpose_;
    transposeUnsent_ = false;
}

void Instance::flushInstead() noexcept
{
    checkAudio("params.flush");
    OutputEvents::Param p = {};
    for (bool more = true; more;)
    {
        events_.clear(); // its notes are dropped
        replayGestureBegins(InputEvents::kCapacity);
        std::uint32_t n = 0;
        while (events_.size() < InputEvents::kCapacity && toAudio_.pop(p))
        {
            ++n;
            if (p.kind == OutputEvents::Param::Value)
            {
                RtParamView info {};
                const bool known = rtParam(p.id, info);
                events_.paramValue(0, p.id, p.value, known ? info.cookie : nullptr);
            }
            else
                events_.paramGesture(p.kind == OutputEvents::Param::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                          : CLAP_EVENT_PARAM_GESTURE_END,
                                     0, p.id);
        }
        more = events_.size() == InputEvents::kCapacity;
        if (paramsExt_ != nullptr && paramsExt_->flush != nullptr)
            call(offline_, [this] { paramsExt_->flush(plugin_, events_.list(), out_.list()); });
        delivered_.fetch_add(n, std::memory_order_release); // in the plug-in's state now (Instance.h "State")
        for (std::uint32_t k = 0; k < out_.paramCount(); ++k)
        {
            if (playerGesture(out_.param(k)))
                continue;
            report(out_.param(k));
            pluginEdited_.store(true, std::memory_order_relaxed);
        }
        out_.clear();
    }
    events_.clear();
}

void Instance::dropEvents() noexcept
{
    // The notes pushed for this block never reach it, so none of them is held; nor is an earlier one (the block that
    // detached a running plug-in choked what it held; one that cannot start was given none).
    events_.clear();
    heldNone();
    owedCount_ = 0;
    midiNoteChannels_ = 0;
    voices_ = 0;
    noteEnded_ = false;
}

void Instance::stopProcessing() noexcept
{
    checkAudio("stop_processing");
    if (plugin_->stop_processing != nullptr)
        call(offline_, [this] { plugin_->stop_processing(plugin_); });
    processing_.store(false, std::memory_order_release);
    dropEvents();
    letGo();
}

void Instance::letGo() noexcept
{
    std::uint8_t s = Running;
    if (! audio_.compare_exchange_strong(s, Idle, std::memory_order_acq_rel))
        audio_.store(Detached, std::memory_order_release); // a detach was requested meanwhile
}

void Instance::resetNow() noexcept
{
    ScopedAudioCall callGuard(inAudioCall_);
    if (audio_.load(std::memory_order_seq_cst) == Detached)
        return;
    if (! processing_.load(std::memory_order_relaxed) || plugin_->reset == nullptr)
        return;
    checkAudio("reset");
    call(offline_, [this] { plugin_->reset(plugin_); });
    transposeUnsent_ = true;
}

void Instance::stopNow() noexcept
{
    ScopedAudioCall callGuard(inAudioCall_);
    if (audio_.load(std::memory_order_seq_cst) == Detached)
        return;
    if (processing_.load(std::memory_order_relaxed))
        stopProcessing();
}

void Instance::sleepCheck(clap_process_status st, float peak, bool inputActive, std::uint32_t frames) noexcept
{
    if (st == CLAP_PROCESS_ERROR)
    {
        processErrors_.fetch_add(1, std::memory_order_relaxed);
        // The releases of what it plays find it stopped: silenced now, or it would play on when it wakes.
        if (notesHeld() > 0 || voices_ > 0 || events_.size() > 0)
            resetNow();
        stopProcessing();
        return;
    }
    if (notesHeld() > 0 || events_.size() > 0 || inputActive || peak > kQuiet)
    {
        releasedAndQuiet_.store(false, std::memory_order_release);
        quietBlocks_ = 0;
        quietFrames_ = 0;
        return;
    }
    // Local sequencers can renew request_process each block even when the host transport is stopped.
    const bool requestedRest = st == CLAP_PROCESS_CONTINUE && processRequested_.load(std::memory_order_acquire);
    const bool transportRest = st == CLAP_PROCESS_CONTINUE && transportPlaying_ && receivesTransport_;
    quietBlocks_ = frames == engine::kBlockFrames && ! transportRest && ! requestedRest
                       ? std::min(quietBlocks_ + 1, kIdleBlocks)
                       : 0;
    quietFrames_ = requestedRest ? 0 : quietFrames_ + frames;
    if (noteEnded_ && voices_ <= 0)
        releasedAndQuiet_.store(true, std::memory_order_release);
    // An effect can still have input in flight before its reported tail starts. Its own idle
    // timer must wait for that output even when the enclosing FX slot is still rendering it.
    const bool effect = role_ == Role::Effect;
    const auto tailEnd = static_cast<std::int64_t>(tailFrames_) + (effect ? latency_ : 0u);
    const bool tailDone = tailFrames_ < INT32_MAX && quietFrames_ >= tailEnd;
    bool sleep = false;
    switch (st)
    {
        case CLAP_PROCESS_SLEEP:
        case CLAP_PROCESS_CONTINUE_IF_NOT_QUIET: sleep = true; break;
        case CLAP_PROCESS_TAIL:
            // Without a tail extension use the ordinary idle timeout for an effect.
            sleep = tailDone && (! effect || tailFrames() >= 0 || quietBlocks_ >= kIdleBlocks);
            break;
        default: sleep = quietBlocks_ >= kIdleBlocks && (! effect || tailDone); break;
    }
    if (sleep)
        stopProcessing();
}

int Instance::tailFrames() const noexcept
{
    if (tailExt_ == nullptr || tailExt_->get == nullptr)
        return -1;
    return tailFrames_ >= static_cast<std::uint32_t>(INT32_MAX) ? INT32_MAX : static_cast<int>(tailFrames_);
}

bool Instance::routeTracks(const base::TrackInputs& tracks, int offset, int frames) noexcept
{
    const auto* ext = trackExt_.load(std::memory_order_acquire);
    audioToken_.store(base::rt::threadToken(), std::memory_order_release); // asleep, no start marked this thread
    bool sounds = false;
    for (std::size_t k = 0; k < routed_.size(); ++k)
    {
        routed_[k] = {};
        const auto channels = ports_.inputs[k];
        if (static_cast<int>(k) == ports_.declaredIn || channels < 1 || channels > 2)
            continue;
        const auto port = static_cast<std::uint32_t>(k);
        const auto track = call(offline_, [&] { return ext->wanted(plugin_, port); });
        if (track < 1 || track > static_cast<std::uint32_t>(base::kTracks) || static_cast<int>(track) == tracks.own)
            continue;
        tracks.feed->want(static_cast<int>(track) - 1);
        const auto* sound = tracks.heard ? tracks.feed->sound(static_cast<int>(track) - 1) : nullptr;
        if (sound == nullptr)
            continue;
        routed_[k] = {sound->l + offset, sound->r + offset};
        sounds = sounds || ! silent(routed_[k].left, frames) || ! silent(routed_[k].right, frames);
    }
    return sounds;
}

bool Instance::hearsTracks(const base::TrackInputs& tracks) noexcept
{
    if (tracks.feed == nullptr || trackExt_.load(std::memory_order_acquire) == nullptr)
        return false;
    ScopedAudioCall callGuard(inAudioCall_);
    return audio_.load(std::memory_order_seq_cst) != Detached && routeTracks(tracks, 0, engine::kBlockFrames);
}

bool Instance::process(const engine::BlockContext& ctx, const float* inL, const float* inR, float* outL, float* outR,
                       const base::TrackInputs& tracks) noexcept
{
    generated_.count = 0;
    generated_.block = ctx.blockIndex;
    generated_.reset = true;
    const auto frames = static_cast<std::uint32_t>(std::clamp(ctx.frames, 0, static_cast<int>(maxFrames_)));
    ScopedAudioCall callGuard(inAudioCall_);
    const std::uint8_t state = audio_.load(std::memory_order_seq_cst);
    if (state == Detached)
    {
        dropEvents();
        return false;
    }
    if (frames == 0)
    {
        events_.clear();
        return false;
    }
    const bool detach = state == DetachRequested;
    if ((clipCount_ || offsetsCount_ || motionCount_) && (! clipSynced_ || detach))
        syncClips({}, -1); // fading or removed device
    clipSynced_ = false;
    const bool transportStarted = ctx.startedThisBlock || (ctx.playing && ! transportPlaying_);
    transportPlaying_ = ctx.playing;
    const bool hasInput = ports_.inChannels > 0;
    const bool listens = tracks.feed != nullptr && trackExt_.load(std::memory_order_acquire) != nullptr;
    const bool routedActive = listens && routeTracks(tracks, ctx.offset, static_cast<int>(frames));
    const bool inputActive = (hasInput && (! silent(inL, frames) || ! silent(inR, frames))) || routedActive;
    const bool flush = flushRequested_.exchange(false, std::memory_order_acq_rel);
    if (! processing_.load(std::memory_order_relaxed))
    {
        const bool edits = toAudio_.sizeApprox() != 0;
        const bool asked = processRequested_.exchange(false, std::memory_order_acq_rel);
        const bool wake = events_.size() > 0 || edits || asked || flush || inputActive || transportStarted;
        if (detach)
        {
            audio_.store(Detached, std::memory_order_release); // (not processing: nothing to stop)
            dropEvents();
            return false;
        }
        if (! wake)
        {
            generated_.reset = false; // sleeping generators can still have keys down
            events_.clear();
            return false;
        }
        // Claimed (Idle → Running) for what runs now, start_processing or a flush, so the main thread cannot detach and
        // deactivate it until this block lets go. A failed claim: the main thread detached it since this block began.
        std::uint8_t s = Idle;
        if (! audio_.compare_exchange_strong(s, Running, std::memory_order_acq_rel))
        {
            dropEvents();
            return false;
        }
        audioToken_.store(base::rt::threadToken(), std::memory_order_release);
        if (startFailed_.load(std::memory_order_relaxed) || ! startProcessing())
        {
            // It cannot process: no notes, no audio; what was asked of it arrives by a flush on this thread.
            if (edits || asked || flush)
                flushInstead();
            dropEvents();
            letGo();
            return false;
        }
    }
    else
        processRequested_.store(false, std::memory_order_relaxed);

    sendTranspose(); // before this block's notes and the plug-in's own steps, whatever woke it
    // Host edits at frame 0 (before this block's notes, which are at ≥ 0: the list stays sorted), as many as the list
    // has room for (reserve detach's choke events); the rest stay queued for the next block, which they keep awake.
    OutputEvents::Param p {};
    std::uint64_t taken = 0;
    const auto chokeEvents = static_cast<std::uint32_t>(std::max(1, std::popcount(midiNoteChannels_)));
    const bool chokeAll = detach && (notesHeld() > 0 || owedCount_ > 0);
    bool choked = true;
    const std::uint32_t room = InputEvents::kCapacity - (chokeAll ? chokeEvents : 0u);
    replayGestureBegins(room);
    while (events_.size() < room && toAudio_.pop(p))
    {
        ++taken;
        if (p.kind == OutputEvents::Param::Value && clipActive(p.id))
            continue; // cacheValue already updated the base for the eventual release
        if (p.kind == OutputEvents::Param::Value)
        {
            RtParamView info {};
            const bool known = rtParam(p.id, info);
            events_.paramValue(0, p.id, p.value, known ? info.cookie : nullptr);
        }
        else
            events_.paramGesture(p.kind == OutputEvents::Param::Begin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                                       : CLAP_EVENT_PARAM_GESTURE_END,
                                 0, p.id);
    }
    if (chokeAll)
    {
        // It lets go of the audio thread (a restart, an unmount): what it holds is choked after this block's own
        // events (the block fades out), or a note-off dropped while it is detached would leave the note held.
        engine::notes::NoteEvent choke;
        choke.kind = engine::notes::NoteKind::Choke; // (no note id: every note)
        choke.frame = static_cast<std::uint8_t>(std::min<std::uint32_t>(frames - 1, UINT8_MAX));
        choked = pushNote_(choke, dialect_);
        if (! choked)
            ++droppedNotes_; // the block's own notes fill the list: reset below
        heldNone();
        owedCount_ = 0;
    }
    if (tailChanged_.exchange(false, std::memory_order_acq_rel))
        tailFrames_ = tailExt_ != nullptr && tailExt_->get != nullptr
                          ? call(offline_, [this] { return tailExt_->get(plugin_); })
                          : 0;

    // Port buffers: the main input gets the track or live pair (mono: the L+R average), the others the track they ask
    // for (routeTracks) or silence.
    for (std::size_t k = 0; k < inBufs_.size(); ++k)
    {
        auto& b = inBufs_[k];
        const bool main = hasInput && static_cast<int>(k) == ports_.mainIn;
        const Routed from = main ? Routed {inL, inR} : listens ? routed_[k] : Routed {};
        const bool fed = from.left != nullptr || from.right != nullptr;
        b.constant_mask = fed ? 0u : (std::uint64_t {1} << b.channel_count) - 1;
        for (std::uint32_t c = 0; c < b.channel_count; ++c)
        {
            float* d = b.data32[c];
            if (! fed)
                std::memset(d, 0, frames * sizeof(float));
            else if (b.channel_count == 1)
                for (std::uint32_t i = 0; i < frames; ++i)
                    d[i] = 0.5f * ((from.left != nullptr ? from.left[i] : 0.0f) +
                                   (from.right != nullptr ? from.right[i] : 0.0f));
            else
            {
                const auto* input = c == 0 ? from.left : from.right;
                if (input != nullptr)
                    std::memcpy(d, input, frames * sizeof(float));
                else
                    std::memset(d, 0, frames * sizeof(float));
            }
        }
    }
    for (auto& b : outBufs_)
        b.constant_mask = 0;
    const clap_event_transport_t transport = transportOf(ctx);
    clap_process_t proc {};
    // Keep the clock advancing across skipped blocks and when an insert is attached mid-session.
    const auto engineTime = static_cast<std::int64_t>(ctx.blockIndex) * engine::kBlockFrames + ctx.offset;
    proc.steady_time = std::max(steadyTime_, engineTime);
    proc.frames_count = frames;
    proc.transport = &transport;
    proc.audio_inputs = inBufs_.empty() ? nullptr : inBufs_.data();
    proc.audio_inputs_count = static_cast<std::uint32_t>(inBufs_.size());
    proc.audio_outputs = outBufs_.empty() ? nullptr : outBufs_.data();
    proc.audio_outputs_count = static_cast<std::uint32_t>(outBufs_.size());
    proc.in_events = events_.list();
    proc.out_events = out_.list();
    checkAudio("process");
    const bool timed = processTimingOn_.load(std::memory_order_relaxed);
    const auto callStart = timed ? base::os::monotonicNs() : 0;
    const clap_process_status st = call(offline_, [&] { return plugin_->process(plugin_, &proc); });
    if (timed)
        processTiming_.add(base::os::monotonicNs() - callStart);
    if (releasing_)
    {
        released_.store(nextRelease_++, std::memory_order_release);
        releasing_ = false;
    }
    if (taken != 0)
        delivered_.fetch_add(taken, std::memory_order_release); // the plug-in has them now (Instance.h "State")
    steadyTime_ = proc.steady_time + frames;
    events_.clear();
    // The releases the full list had no room for open the next block, for which sleepCheck() keeps it awake.
    static_assert(kOwed + kMidiChannels <= InputEvents::kCapacity);
    for (std::uint32_t k = 0; k < owedCount_; ++k)
        pushNote_(owed_[k], dialect_);
    owedCount_ = 0;

    for (std::uint32_t k = 0; k < out_.paramCount(); ++k)
    {
        if (playerGesture(out_.param(k)))
            continue; // a finger on the plug-in's own control: automation keeps off it from here on
        if (clipActive(out_.param(k).id))
            continue; // do not learn an echo of the temporary value as the preset
        report(out_.param(k));
        pluginEdited_.store(true, std::memory_order_relaxed);
    }
    const auto& notes = out_.notes();
    generated_.reset = notes.reset || st == CLAP_PROCESS_ERROR;
    if (!generated_.reset)
    {
        generated_.count = notes.count;
        std::copy_n(notes.events.begin(), notes.count, generated_.events.begin());
    }
    if (const auto ended = out_.noteEnds(); ended > 0)
    {
        voices_ -= static_cast<int>(ended);
        noteEnded_ = true;
    }
    out_.clear();

    bool wrote = false;
    float peak = 0.0f;
    if (st != CLAP_PROCESS_ERROR && ports_.mainOut >= 0)
    {
        const auto& b = outBufs_[static_cast<std::size_t>(ports_.mainOut)];
        const float* l = b.data32[0];
        const float* r = b.channel_count > 1 ? b.data32[1] : b.data32[0];
        const float n = static_cast<float>(frames);
        for (std::uint32_t i = 0; i < frames; ++i)
        {
            float g = 1.0f;
            if (fadeIn_)
                g = static_cast<float>(i + 1) / n;
            else if (detach)
                g = 1.0f - static_cast<float>(i + 1) / n;
            outL[i] = g * l[i];
            outR[i] = g * r[i];
            peak = std::max(peak, std::max(std::fabs(l[i]), std::fabs(r[i])));
        }
        wrote = true;
        fadeIn_ = false;
    }
    if (detach)
    {
        if (! choked)
            resetNow();
        stopProcessing(); // Running → DetachRequested: stopProcessing lands on Detached
        return wrote;
    }
    sleepCheck(st, peak, inputActive, frames);
    return wrote;
}
} // namespace plugin::clap
