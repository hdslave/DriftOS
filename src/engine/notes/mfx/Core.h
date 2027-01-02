// MIDI FX core (ported from tristantinus's SP-16 APP, its own code): real-time, non-destructive note effects per track,
// three slots in series. What the effects see and how their output is timed; the stage that drives the chains is
// MidiFxStage.h, the effects' knobs are params/MidiFx.h.
//
//   events    Ev: a note On with its length in samples (len > 0: the sink ends it itself, so a generated note can never
//             stick) or len < 0 = held until the Off with the same id (live notes). No voice data rides along: a MIDI
//             or PLUGIN sink needs only key, velocity and time.
//   timing    offsets inside the block; later events wait in the slot's fixed queue as countdowns, in steps (synced:
//             a tempo change or a loop wrap needs nothing special) or in samples (ms values), decremented every block,
//             playing or stopped (a pad's echo, a latched arp run while stopped).
//   order     by offset, an Off before an On at the same sample, stable (sortEvents).
//   random    a per-slot xorshift, seeded per track × slot and reset at every PLAY: a render is repeatable.
//   caps      a full queue drops Ons and always takes an Off (it replaces the On that waits longest); a slot's
//             output of one block is capped (kBlockMax) the same way: no stuck note when something has to give.
//
// Plain C++, no allocation, audio thread only.
#pragma once

#include "params/MidiFx.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace engine::notes::mfx
{
namespace fxp = params::midifx;
inline constexpr int kSlots = fxp::kSlots;
inline constexpr int kValues = fxp::kValues;
inline constexpr int kQueue = 48;       // future events per slot
inline constexpr int kBlockMax = 96;    // events per slot per block (fan-out cap: the rest are dropped and counted)
inline constexpr int kMergedMax = 256;  // chain outputs of all tracks in one block
inline constexpr int kStateBytes = 1024; // an effect's state (ARP: its held notes)

enum : std::uint8_t { On = 0, Off = 1 };
enum : std::uint8_t { FromSeq = 1, FromLive = 2 }; // Ev::src

struct Ev
{
    std::int32_t off = 0;  // sample offset in the current block
    std::int32_t len = -1; // On: samples (> 0); < 0 = held until its Off
    std::uint32_t id = 0;  // pairs an Off with its On
    std::uint8_t kind = On, key = 60, vel = 100, src = 0;
    std::uint8_t track = 0;
    std::int32_t audition = 0; // preserved by effects, including delayed notes
};

struct Rng
{
    std::uint32_t s = 0x2545f491u;
    std::uint32_t next() noexcept
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    int below(int n) noexcept { return n <= 1 ? 0 : static_cast<int>(next() % static_cast<std::uint32_t>(n)); }
};

// One block, as every effect sees it.
struct Ctx
{
    int n = 64;                // block length
    double sampleRate = 44100; // samples per second (ms values)
    double sps = 5512.5;       // samples per step (1/16) at the block's tempo
    double pos = 0.0;          // monotonic step position at the block start (free-running while stopped)
    double pass = 0.0;         // the pattern's own position in steps (stopped: pos): SWING's phase
    std::int64_t t0 = 0;       // absolute sample count at the block start
    bool playing = false, started = false;
    int keyRoot = -1;          // MASTER KEY pitch class (−1 = off): scale-aware pitch steps
    bool keyMinor = false;
    const int* groove = nullptr;
    int gridLead = 0;
    std::uint32_t* nextId = nullptr;
    std::uint32_t newId() const noexcept { return ++*nextId; }
    double samplesPerMs() const noexcept { return sampleRate / 1000.0; }
};

// `deg` scale degrees of the MASTER KEY's major / natural minor scale from `key` (a key off the scale first snaps down
// onto it); chromatic semitones without a key. −1 = outside 0–127.
inline int stepPitch(int key, int deg, int root, bool minor) noexcept
{
    if (root < 0)
    {
        const int k = key + deg;
        return k < 0 || k > 127 ? -1 : k;
    }
    static constexpr int kMajor[7] = {0, 2, 4, 5, 7, 9, 11}, kMinor[7] = {0, 2, 3, 5, 7, 8, 10};
    const int* sc = minor ? kMinor : kMajor;
    const int rel = key - root;
    const int oct = static_cast<int>(std::floor(rel / 12.0)), pc = rel - oct * 12;
    int d = 0;
    for (int i = 0; i < 7; ++i)
        if (sc[i] <= pc)
            d = i;
    int td = d + deg;
    const int o2 = oct + static_cast<int>(std::floor(td / 7.0));
    td -= static_cast<int>(std::floor(td / 7.0)) * 7;
    const int k = root + o2 * 12 + sc[td];
    return k < 0 || k > 127 ? -1 : k;
}

// The future events of one slot (countdowns relative to the current block's start).
struct Queue
{
    struct Q
    {
        Ev e;
        double wait = 0.0;
        bool synced = false;
        std::int64_t born = 0; // absolute sample at which it entered the slot
    };
    Q q[kQueue];
    int n = 0, drops = 0;
    struct Child { std::uint32_t owner, id; };
    Child voices[kQueue] {};
    int children = 0;
    void clear() noexcept { n = children = 0; }
    void push(const Ev& e, double wait, bool synced, std::int64_t born = 0) noexcept
    {
        if (n >= kQueue)
        { // full: an Off always gets in (no stuck note), in place of the On that waits longest
            if (e.kind != Off)
            {
                ++drops;
                return;
            }
            int w = -1;
            double wm = -1e300;
            for (int i = 0; i < n; ++i)
                if (q[i].e.kind == On && q[i].wait > wm)
                {
                    wm = q[i].wait;
                    w = i;
                }
            ++drops;
            if (w >= 0)
                q[w] = {e, wait, synced, born};
            return;
        }
        q[n++] = {e, wait, synced, born};
    }
    // The release of held note `id` left the slot at `now` while its start still waits here (the slot's SHIFT or SWING
    // changed, or the slot was bypassed or given another effect, in between): the start becomes a note as long as the
    // key was held, and the release is spent. False when no such start waits.
    static std::int32_t heldLength(std::int64_t born, std::int64_t now) noexcept
    {
        return static_cast<std::int32_t>(std::clamp<std::int64_t>(now - born, 32, INT32_MAX));
    }
    bool adoptRelease(std::uint32_t id, std::int64_t now) noexcept
    {
        for (int i = 0; i < n; ++i)
            if (q[i].e.kind == On && q[i].e.id == id && q[i].e.len < 0)
            {
                q[i].e.len = heldLength(q[i].born, now);
                return true;
            }
        return false;
    }
    void elapse(double samples, double steps) noexcept
    {
        for (int i = 0; i < n; ++i)
            q[i].wait -= q[i].synced ? steps : samples;
    }
};

// Where an effect writes: this block's output, or its slot's queue for later.
class Emit
{
public:
    Emit(Ev* o, int cap, Queue& q, const Ctx& c) noexcept : out_(o), cap_(cap), q_(q), c_(c) {}
    // At `x` samples from the block start (beyond the block: queued in samples).
    void at(const Ev& e, double x) noexcept
    {
        if (x < 0.0)
            x = 0.0;
        if (x < c_.n - 1e-9)
            put(e, static_cast<int>(x + 1e-6 < c_.n ? x + 1e-6 : c_.n - 1));
        else
            q_.push(e, x, false, c_.t0 + e.off);
    }
    // At `s` steps from the block start (beyond the block: queued in steps).
    void atSteps(const Ev& e, double s) noexcept
    {
        if (s < 0.0)
            s = 0.0;
        const double x = s * c_.sps;
        if (x < c_.n - 1e-9)
            put(e, static_cast<int>(x + 1e-6 < c_.n ? x + 1e-6 : c_.n - 1));
        else
            q_.push(e, s, true, c_.t0 + e.off);
    }
    void child(const Ev& e, std::uint32_t owner) noexcept
    {
        if (e.len < 0)
        {
            if (q_.children == kQueue || n_ == cap_) { ++drops; return; }
            q_.voices[q_.children++] = {owner, e.id};
        }
        now(e);
    }
    void releaseChildren(Ev e) noexcept
    {
        const auto owner = e.id;
        for (int i = q_.children - 1; i >= 0; --i)
            if (q_.voices[i].owner == owner)
            {
                e.id = q_.voices[i].id;
                q_.voices[i] = q_.voices[--q_.children];
                now(e);
            }
    }
    void now(const Ev& e) noexcept { put(e, e.off); }
    void put(const Ev& e, int off) noexcept { put(e, off, c_.t0 + e.off); }
    void put(const Ev& e, int off, std::int64_t born) noexcept
    {
        if (n_ >= cap_)
        { // full: an Off replaces the latest On
            if (e.kind == Off)
                for (int i = n_ - 1; i >= 0; --i)
                    if (out_[i].kind == On)
                    {
                        out_[i] = e;
                        out_[i].off = off;
                        break;
                    }
            ++drops;
            return;
        }
        out_[n_] = e;
        out_[n_].off = off;
        if (e.kind == On && e.len < 0)
        {
            born_[n_] = born;
            held_ = true;
        }
        ++n_;
    }
    // A delayed attack may already have left the queue when its release overtakes it. Pair
    // them before sorting (Off precedes On at equal offsets) and keep the actual held time.
    void pairReleases() noexcept
    {
        if (!held_ || n_ < 2)
            return;
        bool spent = false;
        for (int i = 0; i < n_; ++i)
        {
            auto& release = out_[i];
            if (release.kind != Off)
                continue;
            for (int j = 0; j < n_; ++j)
            {
                auto& attack = out_[j];
                if (attack.id != release.id || attack.kind != On || attack.len >= 0 || attack.off < release.off)
                    continue;
                attack.len = Queue::heldLength(born_[j], c_.t0 + release.off);
                release.off = -1;
                spent = true;
                break;
            }
        }
        if (spent)
            n_ = static_cast<int>(std::remove_if(out_, out_ + n_, [](const Ev& e) { return e.off < 0; }) - out_);
    }
    int count() const noexcept { return n_; }
    void keep(int n) noexcept { n_ = n < n_ ? n : n_; } // the first n events stay
    Ev* events() const noexcept { return out_; }
    const Ctx& ctx() const noexcept { return c_; }
    int drops = 0;

private:
    std::int64_t born_[kBlockMax]; // only written and read for held attacks
    bool held_ = false;
    Ev* out_;
    int cap_, n_ = 0;
    Queue& q_;
    const Ctx& c_;
};

// One effect's code. The state lives in the slot's fixed bytes (kStateBytes); init constructs it.
struct Kernel
{
    fxp::Type type = fxp::Type::None;
    void (*init)(void* state) noexcept = nullptr;
    void (*process)(void* state, const int* values, const Ctx&, Rng&, const Ev* in, int nin, Emit&) noexcept = nullptr;
    void (*stop)(void* state) noexcept = nullptr; // transport STOP (optional)
};
const Kernel* kernel(fxp::Type) noexcept; // null for None

// By offset, an Off before an On at the same sample; stable.
inline void sortEvents(Ev* e, int n) noexcept
{
    for (int i = 1; i < n; ++i)
        for (int j = i; j > 0; --j)
        {
            const Ev& a = e[j - 1];
            const Ev& b = e[j];
            if (b.off < a.off || (b.off == a.off && b.kind == Off && a.kind == On))
            {
                const Ev x = e[j];
                e[j] = e[j - 1];
                e[j - 1] = x;
            }
            else
                break;
        }
}

// One slot of one track.
struct Slot
{
    const Kernel* kernel = nullptr;
    int values[kValues] {};
    std::array<int, 64> groove {};
    int gridLead = 0;
    Queue queue;
    Rng rng;
    std::uint32_t seed = 1;
    alignas(16) unsigned char state[kStateBytes] {};
    // Another type (or none): fresh state. The queue is kept: what this slot already sent rings on.
    void setKernel(const Kernel* k) noexcept
    {
        kernel = k;
        rng.s = seed;
        if (k != nullptr && k->init != nullptr)
            k->init(state);
    }
};

struct Chain
{
    Slot slot[kSlots];
    bool any() const noexcept
    {
        for (const auto& s : slot)
            if (s.kernel != nullptr)
                return true;
        return false;
    }
    bool pending() const noexcept
    {
        for (const auto& s : slot)
            if (s.queue.n > 0 || s.queue.children > 0)
                return true;
        return false;
    }
};
} // namespace engine::notes::mfx
