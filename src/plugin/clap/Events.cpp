#include "plugin/clap/Events.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace plugin::clap
{
namespace
{
clap_event_header_t header(std::uint32_t size, std::uint16_t type, std::uint32_t time) noexcept
{
    clap_event_header_t h {};
    h.size = size;
    h.time = time;
    h.space_id = CLAP_CORE_EVENT_SPACE_ID;
    h.type = type;
    h.flags = 0;
    return h;
}
} // namespace

void NoteEcho::collect(const InputEvents& input, const engine::notes::PluginNotes& output,
                       engine::notes::PluginNotes& generated) noexcept
{
    generated.count = 0;
    if (output.reset)
    {
        paired = {};
        return;
    }
    if (!output.count)
        return;
    std::array<std::uint16_t, 128> sent {};
    for (std::uint32_t i = 0; i < input.size(); ++i)
    {
        const auto* h = input.at(i);
        if (h->type == CLAP_EVENT_NOTE_ON)
        {
            clap_event_note_t n {};
            std::memcpy(&n, h, sizeof n);
            if (n.key >= 0 && n.key < 128 && n.channel >= 0 && n.channel < 16) // lint-ok: CLAP channels
                sent[static_cast<unsigned>(n.key)] |= static_cast<std::uint16_t>(1u << n.channel);
        }
        else if (h->type == CLAP_EVENT_MIDI)
        {
            clap_event_midi_t m {};
            std::memcpy(&m, h, sizeof m);
            if ((m.data[0] & 0xf0) == 0x90 && m.data[1] < 128 && m.data[2])
                sent[m.data[1]] |= static_cast<std::uint16_t>(1u << (m.data[0] & 0x0f)); // lint-ok: MIDI channel nibble
        }
    }
    for (unsigned i = 0; i < output.count; ++i)
    {
        const auto& n = output.events[i];
        const auto bit = static_cast<std::uint16_t>(1u << n.channel);
        const bool copy = ((n.velocity ? sent : paired)[n.key] & bit) != 0;
        if (copy && n.velocity)
            paired[n.key] |= bit;
        else
            paired[n.key] &= static_cast<std::uint16_t>(~bit);
        if (!copy)
            generated.add(n);
    }
}

InputEvents::InputEvents() noexcept
{
    iface_.ctx = this;
    iface_.size = [](const clap_input_events_t* l) noexcept -> std::uint32_t {
        return static_cast<const InputEvents*>(l->ctx)->count_;
    };
    iface_.get = [](const clap_input_events_t* l, std::uint32_t i) noexcept -> const clap_event_header_t* {
        return static_cast<const InputEvents*>(l->ctx)->at(i);
    };
}

InputEvents::Item* InputEvents::slot(std::uint32_t time, bool beforeNotes) noexcept
{
    if (count_ >= kCapacity)
    {
        ++dropped_;
        return nullptr;
    }
    std::uint32_t at = count_;
    while (at > 0 && items_[at - 1].header.time > time)
        --at;
    // The modulator needs this block's hits. Insert the resulting temporary values before those notes,
    // preserving the order of the values themselves (a release followed by another point can share a frame).
    if (beforeNotes)
        while (at > 0 && items_[at - 1].header.time == time && items_[at - 1].header.type != CLAP_EVENT_PARAM_VALUE)
            --at;
    for (std::uint32_t i = count_; i > at; --i)
        items_[i] = items_[i - 1];
    ++count_;
    return &items_[at];
}

bool InputEvents::note(std::uint16_t type, std::uint32_t time, std::int32_t noteId, std::int16_t port,
                       std::int16_t channel, std::int16_t key, double velocity, std::uint32_t flags) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_note_t n {};
    n.header = header(sizeof(clap_event_note_t), type, time);
    n.header.flags = flags;
    n.note_id = noteId;
    n.port_index = port;
    n.channel = channel;
    n.key = key;
    n.velocity = velocity;
    it->note = n;
    return true;
}

bool InputEvents::expression(std::int32_t expressionId, std::uint32_t time, std::int32_t noteId, std::int16_t port,
                             std::int16_t channel, std::int16_t key, double value) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_note_expression_t x {};
    x.header = header(sizeof(clap_event_note_expression_t), CLAP_EVENT_NOTE_EXPRESSION, time);
    x.expression_id = expressionId;
    x.note_id = noteId;
    x.port_index = port;
    x.channel = channel;
    x.key = key;
    x.value = value;
    it->expression = x;
    return true;
}

bool InputEvents::midi(std::uint32_t time, std::uint16_t port, std::uint8_t status, std::uint8_t d1,
                       std::uint8_t d2) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_midi_t m {};
    m.header = header(sizeof(clap_event_midi_t), CLAP_EVENT_MIDI, time);
    m.port_index = port;
    m.data[0] = status;
    m.data[1] = d1;
    m.data[2] = d2;
    it->midi = m;
    return true;
}

bool InputEvents::paramValue(std::uint32_t time, clap_id id, double value, void* cookie, bool beforeNotes) noexcept
{
    Item* it = slot(time, beforeNotes);
    if (it == nullptr)
        return false;
    clap_event_param_value_t p {};
    p.header = header(sizeof(clap_event_param_value_t), CLAP_EVENT_PARAM_VALUE, time);
    p.param_id = id;
    p.cookie = cookie;
    p.note_id = -1;
    p.port_index = -1;
    p.channel = -1;
    p.key = -1;
    p.value = value;
    it->param = p;
    return true;
}

bool InputEvents::paramGesture(std::uint16_t type, std::uint32_t time, clap_id id) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_param_gesture_t g {};
    g.header = header(sizeof(clap_event_param_gesture_t), type, time);
    g.param_id = id;
    it->gesture = g;
    return true;
}

bool InputEvents::paramMod(std::uint32_t time, clap_id id, double amount, void* cookie) noexcept
{
    Item* it = slot(time);
    if (it == nullptr)
        return false;
    clap_event_param_mod_t m {};
    m.header = header(sizeof(clap_event_param_mod_t), CLAP_EVENT_PARAM_MOD, time);
    m.param_id = id;
    m.cookie = cookie;
    m.note_id = -1;
    m.port_index = -1;
    m.channel = -1;
    m.key = -1;
    m.amount = amount;
    it->mod = m;
    return true;
}

OutputEvents::OutputEvents() noexcept
{
    iface_.ctx = this;
    iface_.try_push = &OutputEvents::tryPush;
}

bool OutputEvents::tryPush(const clap_output_events_t* list, const clap_event_header_t* e) noexcept
{
    auto& self = *static_cast<OutputEvents*>(list->ctx);
    if (e != nullptr && e->size < sizeof(clap_event_header_t))
        return false;
    if (e == nullptr || e->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return true; // accepted, not ours
    switch (e->type)
    {
        case CLAP_EVENT_PARAM_VALUE:
        case CLAP_EVENT_PARAM_GESTURE_BEGIN:
        case CLAP_EVENT_PARAM_GESTURE_END:
        {
            if (self.params_ >= kCapacity)
            {
                ++self.dropped_;
                return false;
            }
            Param p {};
            if (e->type == CLAP_EVENT_PARAM_VALUE)
            {
                // Copied out: the plug-in's event need not be 8-byte aligned for the double (ARMv7 traps), and a
                // short event is refused.
                clap_event_param_value_t v {};
                if (e->size < sizeof v)
                    return false;
                std::memcpy(&v, e, sizeof v);
                p = {Param::Value, (v.header.flags & CLAP_EVENT_DONT_RECORD) != 0, v.param_id, v.value};
            }
            else
            {
                clap_event_param_gesture_t gesture {};
                if (e->size < sizeof gesture)
                    return false;
                std::memcpy(&gesture, e, sizeof gesture);
                p = {e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? Param::Begin : Param::End, false, gesture.param_id,
                     0.0};
            }
            self.param_[self.params_++] = p;
            return true;
        }
        case CLAP_EVENT_MIDI:
        case CLAP_EVENT_NOTE_ON:
        case CLAP_EVENT_NOTE_OFF:
        case CLAP_EVENT_NOTE_CHOKE:
        {
            engine::notes::PluginNotes::Event note {e->time, 0, 0, 0, !(e->flags & CLAP_EVENT_DONT_RECORD)};
            if (e->type == CLAP_EVENT_MIDI)
            {
                clap_event_midi_t midi {};
                if (e->size < sizeof midi)
                    return false;
                std::memcpy(&midi, e, sizeof midi);
                const int type = midi.data[0] & 0xf0;
                if (type == 0xb0 && (midi.data[1] == 120 || midi.data[1] == 123))
                    self.notes_.reset = true;
                if (type != 0x80 && type != 0x90)
                    return true;
                if (midi.data[1] > 127 || midi.data[2] > 127)
                    return false;
                note.channel = midi.data[0] & 0x0f; // lint-ok: MIDI channel nibble
                note.key = midi.data[1];
                note.velocity = type == 0x90 ? midi.data[2] : 0;
            }
            else
            {
                clap_event_note_t n {};
                if (e->size < sizeof n)
                    return false;
                std::memcpy(&n, e, sizeof n);
                if (n.key < 0 || n.channel < 0)
                {
                    if (e->type == CLAP_EVENT_NOTE_ON)
                        return false;
                    self.notes_.reset = true;
                    return true;
                }
                if (n.key > 127 || n.channel > 15)
                    return false;
                note.id = n.note_id;
                note.channel = static_cast<std::uint8_t>(n.channel);
                note.key = static_cast<std::uint8_t>(n.key);
                if (e->type == CLAP_EVENT_NOTE_ON)
                {
                    if (!std::isfinite(n.velocity))
                        return false;
                    note.velocity = static_cast<std::uint8_t>(std::max(1L, std::lround(std::clamp(n.velocity, 0.0, 1.0) * 127.0)));
                }
            }
            if (self.notes_.add(note))
                return true;
            ++self.dropped_;
            return false;
        }
        case CLAP_EVENT_NOTE_END:
            if (e->size < sizeof(clap_event_note_t))
                return false;
            if (self.noteEnds_ >= kCapacity)
            {
                ++self.dropped_;
                return false;
            }
            std::memcpy(&self.noteEnd_[self.noteEnds_++], e, sizeof(clap_event_note_t));
            return true;
        default: return true;
    }
}

bool pushNote(InputEvents& out, NoteDialect dialect, std::int16_t port, const engine::notes::NoteEvent& e,
              std::uint32_t frames) noexcept
{
    using engine::notes::NoteKind;
    const std::uint32_t t = std::min<std::uint32_t>(e.frame, frames > 0 ? frames - 1 : 0);
    constexpr int kMidiChannels = 16; // lint-ok: the MIDI 1.0 channel count, not a track count
    const int channel = e.channel % kMidiChannels;
    const auto ch = static_cast<std::int16_t>(channel);
    // The pitch the router resolved: note 60 + the event's semitones (MIDI key − 60, scale pad, transpose).
    const auto key = static_cast<std::int16_t>(std::clamp(60 + e.semitones, 0, 127));
    const auto status = [&](std::uint8_t hi) noexcept { return static_cast<std::uint8_t>(hi | channel); };
    const auto upPort = static_cast<std::uint16_t>(std::max<std::int16_t>(port, 0));
    // The engine's ids start at 1; kNoNote (0) names no note, which CLAP writes -1 (sp16plugins 4.4).
    const std::int32_t id = e.noteId > engine::notes::kNoNote ? e.noteId : -1;
    if (dialect == NoteDialect::None)
        return false;
    // Played by hand, not by the track's steps: a plug-in that rearranges the sequencer's notes leaves these alone.
    using engine::notes::NoteSource;
    const std::uint32_t flags =
        e.source == NoteSource::Sequencer || e.source == NoteSource::Retrigger ? 0 : CLAP_EVENT_IS_LIVE;
    switch (e.kind)
    {
        case NoteKind::On:
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_ON, t, id, port, ch, key,
                                std::clamp(e.velocity / 127.0, 0.0, 1.0), flags);
            return out.midi(t, upPort, status(0x90), static_cast<std::uint8_t>(key),
                            static_cast<std::uint8_t>(std::clamp<int>(e.velocity, 1, 127)));
        case NoteKind::Off:
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_OFF, t, id, port, ch, key,
                                std::clamp(e.velocity / 127.0, 0.0, 1.0), flags);
            return out.midi(t, upPort, status(0x80), static_cast<std::uint8_t>(key),
                            static_cast<std::uint8_t>(std::clamp<int>(e.velocity, 0, 127)));
        case NoteKind::Choke:
            // One note (by id) stops at once; without an id every note does (MIDI: All Sound Off).
            if (id >= 0)
            {
                if (dialect == NoteDialect::Clap)
                    return out.note(CLAP_EVENT_NOTE_CHOKE, t, id, port, ch, key, 0.0);
                return out.midi(t, upPort, status(0x80), static_cast<std::uint8_t>(key), 0);
            }
            // A wildcard has port, channel, key and note id all -1 (sp16plugins 4.5).
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_CHOKE, t, -1, -1, -1, -1, 0.0);
            return out.midi(t, upPort, status(0xb0), 120, 0);
        case NoteKind::AllOff:
            // Every note released, tails ring (transport stop, a scene switch, MIDI All Notes Off): a wildcard
            // NOTE_OFF (port, key, channel and id -1), or CC 123.
            if (dialect == NoteDialect::Clap)
                return out.note(CLAP_EVENT_NOTE_OFF, t, -1, -1, -1, -1, 0.0);
            return out.midi(t, upPort, status(0xb0), 123, 0);
        case NoteKind::Bend:
        {
            if (! std::isfinite(e.value))
                return false;
            if (dialect == NoteDialect::Clap)
                return out.expression(CLAP_NOTE_EXPRESSION_TUNING, t, -1, port, ch, -1, static_cast<double>(e.value));
            const int v = std::clamp(static_cast<int>(std::lround(8192.0 + static_cast<double>(e.value) / 2.0 * 8192.0)), 0, 16383);
            return out.midi(t, upPort, status(0xe0), static_cast<std::uint8_t>(v & 0x7f),
                            static_cast<std::uint8_t>(v >> 7));
        }
        case NoteKind::Pressure:
            if (! std::isfinite(e.value))
                return false;
            if (dialect == NoteDialect::Clap)
                return out.expression(CLAP_NOTE_EXPRESSION_PRESSURE, t, -1, port, ch, -1,
                                      std::clamp(static_cast<double>(e.value), 0.0, 1.0));
            return out.midi(t, upPort, status(0xd0),
                            static_cast<std::uint8_t>(std::clamp(std::lround(e.value * 127.0f), 0L, 127L)), 0);
        case NoteKind::PolyPressure:
            if (dialect == NoteDialect::Clap)
                return out.expression(CLAP_NOTE_EXPRESSION_PRESSURE, t, -1, port, ch, e.key,
                                      std::clamp(e.velocity / 127.0, 0.0, 1.0));
            return out.midi(t, upPort, status(0xa0), static_cast<std::uint8_t>(e.key),
                            static_cast<std::uint8_t>(std::clamp<int>(e.velocity, 0, 127)));
        case NoteKind::Program:
            return dialect == NoteDialect::Midi && out.midi(t, upPort, status(0xc0), e.key, 0);
        case NoteKind::Cc:
            if (dialect == NoteDialect::Clap || ! std::isfinite(e.value))
                return false; // no CLAP counterpart; a plug-in that wants CCs declares the MIDI dialect too
            return out.midi(t, upPort, status(0xb0), static_cast<std::uint8_t>(e.key & 0x7f),
                            static_cast<std::uint8_t>(std::clamp(std::lround(e.value), 0L, 127L)));
        case NoteKind::Expr:
        case NoteKind::Half:
        case NoteKind::LockOnly: return false;
    }
    return false;
}
} // namespace plugin::clap
