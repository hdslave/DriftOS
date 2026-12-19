#include "engine/notes/TouchArp.h"
#include "engine/notes/mfx/effects/Arp.h"

namespace engine::notes
{
void TouchArp::arm(int scene, int track, bool keys, bool plugin) noexcept
{
    if (! matches(scene, track, plugin) || capture_ != keys)
    {
        interrupt();
        n_ = 0;
        capture_ = keys;
        scene_ = scene;
        track_ = track;
        plugin_ = plugin;
    }
}
bool TouchArp::capture(const NoteEvent& e) noexcept
{
    if (! capture_ || track_ != e.track)
        return false;
    if (e.kind == NoteKind::AllOff || e.kind == NoteKind::Choke)
    {
        n_ = 0;
        inputCount_ = count_ = 0;
        inputDirty_ = chordDirty_ = true;
        return false;
    }
    if (e.source != NoteSource::Pad && e.source != NoteSource::Midi)
        return false;
    if (e.kind == NoteKind::On && e.noteId != kNoNote)
    {
        if (n_ >= static_cast<int>(keys_.size()))
            return false;
        inputCount_ = 0; // a new press replaces the chord retained by HOLD
        inputDirty_ = true;
        keys_[static_cast<std::size_t>(n_++)] = {e.noteId, e.semitones, e.absoluteNote, e.scalePad ? e.pad : -1};
        return true;
    }
    for (int i = 0; i < n_; ++i)
    {
        if (keys_[static_cast<std::size_t>(i)].id != e.noteId)
            continue;
        if (e.kind == NoteKind::Off || e.padReleased)
        {
            --n_;
            inputDirty_ = true;
            for (int j = i; j < n_; ++j)
                keys_[static_cast<std::size_t>(j)] = keys_[static_cast<std::size_t>(j + 1)];
        }
        return true;
    }
    return false;
}

void TouchArp::setPadScale(std::optional<model::touch::PadScale> scale) noexcept
{
    if (scale == padScale_)
        return;
    padScale_ = scale;
    chordDirty_ = true;
    rootPads_ = padScale_ ? padScale_->rootPads() : 0;
    if (padScale_)
        for (int pad = 0; pad < base::kPads; ++pad)
            padKeys_[static_cast<std::size_t>(pad)] = padScale_->key(pad);
}

void TouchArp::updateChord(int firstNote, bool hold) noexcept
{
    // HOLD keeps the captured inputs, including their pad identities. The current layout still resolves those pads.
    const bool refreshInputs = ! hold || ! inputCount_ || ! count_;
    if (refreshInputs && (inputDirty_ || firstNote_ != firstNote || (holdingChord_ && ! hold)))
    {
        firstNote_ = firstNote;
        inputDirty_ = false;
        chordDirty_ = true;
        inputCount_ = n_;
        for (int i = 0; i < n_; ++i)
        {
            const auto& k = keys_[static_cast<std::size_t>(i)];
            const int key = firstNote < 0 ? -1 : firstNote + k.offset;
            inputs_[static_cast<std::size_t>(i)] = {k.absolute >= 0 ? k.absolute : key, k.pad};
        }
    }
    holdingChord_ = hold;
    if (! chordDirty_)
        return;
    chordDirty_ = false;
    count_ = 0;
    linkedChord_ = 0;
    for (int i = 0; i < inputCount_; ++i)
    {
        const auto& input = inputs_[static_cast<std::size_t>(i)];
        const bool linked = padScale_ && input.pad >= 0;
        const int key = linked ? padKey(input.pad) : input.key;
        if (key < 0 || key > 127)
            continue;
        bool duplicate = false;
        for (int j = 0; j < count_; ++j)
            if (chord_[static_cast<std::size_t>(j)] == key && ((linkedChord_ >> j & 1u) != 0) == linked)
            {
                duplicate = true;
                break;
            }
        if (! duplicate)
        {
            if (linked)
                linkedChord_ = static_cast<std::uint16_t>(linkedChord_ | (1u << count_));
            chord_[static_cast<std::size_t>(count_++)] = key;
        }
    }
}

void TouchArp::render(const mfx::Ctx& c, const model::touch::Arp& settings, int position, std::uint32_t gesture,
                      const std::array<int, base::kMidiNotesPerStep>& notes, int velocity, int root, bool hold,
                      int rootChoice) noexcept
{
    namespace a = model::touch;
    // Keep elapsed time in audio frames, including the intra-block onset offset. A new grid
    // can retrigger the stream sooner than the requested gate of the previous note.
    if (active_ && elapsed_ < hit_.len)
        elapsed_ += c.n;
    fired_ = false;
    cut_ = reset_ || (active_ && (position < 0 || gesture != gesture_));
    reset_ = false;
    if (cut_)
        active_ = false;
    if (track_ < 0)
    {
        count_ = 0;
        return;
    }
    if (capture_)
        updateChord(notes[0], hold && position >= 0);
    else
    {
        linkedChord_ = 0;
        count_ = 0;
        for (int key : notes)
            if (key >= 0 && key <= 127 && std::find(chord_.begin(), chord_.begin() + count_, key) == chord_.begin() + count_)
                chord_[static_cast<std::size_t>(count_++)] = key;
    }
    if (position < 0 || count_ == 0)
    {
        cut_ = cut_ || active_;
        active_ = false;
        return;
    }
    const auto values = a::effective(settings, position);
    const double interval = params::midifx::syncSteps(a::syncIndex[values[a::Rate]]);
    if (! active_ || c.started)
    {
        step_ = 0;
        next_ = c.pos;
        gesture_ = gesture;
        active_ = true;
    }
    // A running transport owns the phase. At rest the first touch establishes it.
    const double tick = c.playing ? std::ceil(c.pos / interval - mfx::arpfx::kEdge) * interval : next_;
    if (tick >= c.pos + c.n / c.sps - mfx::arpfx::kEdge * interval)
        return;
    next_ = tick + interval;
    mfx::arpfx::State state{};
    for (int i = 0; i < count_; ++i)
    {
        const int input = chord_[static_cast<std::size_t>(i)];
        const int key = linkedChord_ >> i & 1u ? a::linkedPlayKey(input, padScale_->root, values[a::Pitch], values[a::Scale])
                                                : a::playKey(input, root, rootChoice, values[a::Pitch], values[a::Scale]);
        if (key < 0 || key > 127)
            continue;
        auto& h = state.h[state.n++];
        h.e.key = static_cast<std::uint8_t>(key);
        h.order = static_cast<std::uint32_t>(i);
    }
    std::uint8_t seq[mfx::arpfx::kHeld * mfx::arpfx::kMaxOctaves * 2];
    const int length = mfx::arpfx::sequence(state, values[a::Order], values[a::Octaves], seq);
    if (length == 0)
        return;
    const int index = values[a::Order] == params::midifx::arp::Random
                          ? random_.below(length)
                          : static_cast<int>(step_ % static_cast<std::uint32_t>(length));
    const int offset = std::clamp(static_cast<int>((tick - c.pos) * c.sps + 1e-6), 0, c.n - 1);
    const auto column = step_ % marks_.size();
    if (! column)
        marks_ = {};
    else if (elapsed_ + offset < hit_.len && lastPeriod_ > 0)
        marks_[column - 1].gate = static_cast<float>((elapsed_ + offset) / lastPeriod_);
    ++step_;
    hit_ = {};
    hit_.key = static_cast<std::uint8_t>(state.h[seq[index] & 31].e.key + 12 * (seq[index] >> 5));
    hit_.track = static_cast<std::uint8_t>(track_);
    hit_.vel = static_cast<std::uint8_t>(std::clamp(velocity, 1, 127));
    hit_.id = c.newId();
    hit_.src = mfx::FromLive;
    hit_.off = offset;
    hit_.len = std::max(1, static_cast<int>(c.sps * interval * values[a::Gate] * .01));
    lastPeriod_ = c.sps * interval;
    elapsed_ = -offset;
    marks_[column] = {hit_.key, static_cast<float>(hit_.len / lastPeriod_)};
    fired_ = true;
}
} // namespace engine::notes
