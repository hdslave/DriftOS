// Stereo CLAP effects that hold a sound of their own, for an FX slot's second STOP. Each adds the last input that was
// not silent to its output for as long as it runs. Two take notes, and a reset does not end what they hold (as a frozen
// recording may outlive one), only a choke of every note does: a CLAP NOTE_CHOKE wildcard for test.hold.clap, CC 120
// for test.hold.midi. The held sound then fades out over 20 ms, the longest a choke may take. test.hold.reset takes no
// notes, and a reset ends what it holds. New input is held again.
#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace
{
const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};
const std::array<clap_plugin_descriptor_t, 3> kDesc {{
    {CLAP_VERSION, "test.hold.clap", "Hold (CLAP notes)", "test", "", "", "", "1", "", kFeatures},
    {CLAP_VERSION, "test.hold.midi", "Hold (MIDI notes)", "test", "", "", "", "1", "", kFeatures},
    {CLAP_VERSION, "test.hold.reset", "Hold (no notes)", "test", "", "", "", "1", "", kFeatures},
}};

struct Fx
{
    clap_plugin_t plugin {};
    std::array<float, 2> held {};
    float gain = 1.0f, step = 0.0f; // of what it holds; the step a frame once choked
};
constexpr float kFade = 882.0f; // 20 ms at 44.1 kHz
Fx& self(const clap_plugin_t* p) { return *static_cast<Fx*>(p->plugin_data); }

bool portGet(const clap_plugin_t*, std::uint32_t i, bool, clap_audio_port_info_t* info)
{
    if (i != 0)
        return false;
    *info = {};
    std::strcpy(info->name, "Main");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kPorts {[](const clap_plugin_t*, bool) -> std::uint32_t { return 1; }, portGet};
const clap_plugin_note_ports_t kNotePorts {
    [](const clap_plugin_t*, bool input) -> std::uint32_t { return input ? 1 : 0; },
    [](const clap_plugin_t* p, std::uint32_t i, bool input, clap_note_port_info_t* info) {
        if (i != 0 || ! input)
            return false;
        *info = {};
        info->supported_dialects = info->preferred_dialect =
            p->desc == &kDesc[1] ? CLAP_NOTE_DIALECT_MIDI : CLAP_NOTE_DIALECT_CLAP;
        std::strcpy(info->name, "Notes");
        return true;
    }};

bool chokesAll(const clap_event_header_t& h)
{
    if (h.space_id != CLAP_CORE_EVENT_SPACE_ID)
        return false;
    if (h.type == CLAP_EVENT_NOTE_CHOKE)
    {
        const auto& e = reinterpret_cast<const clap_event_note_t&>(h);
        return e.note_id == -1 && e.port_index == -1 && e.channel == -1 && e.key == -1;
    }
    const auto& e = reinterpret_cast<const clap_event_midi_t&>(h);
    return h.type == CLAP_EVENT_MIDI && e.port_index == 0 && e.data[0] == 0xb0 && e.data[1] == 120 && e.data[2] == 0;
}

clap_process_status process(const clap_plugin_t* p, const clap_process_t* pr)
{
    auto& s = self(p);
    std::uint32_t event = 0;
    const std::uint32_t events = pr->in_events->size(pr->in_events);
    for (std::uint32_t i = 0; i < pr->frames_count; ++i)
    {
        for (; event < events; ++event)
        {
            const auto* h = pr->in_events->get(pr->in_events, event);
            if (h->time > i)
                break;
            if (chokesAll(*h))
                s.step = 1.0f / kFade;
        }
        s.gain = std::max(0.0f, s.gain - s.step);
        for (std::size_t c = 0; c < 2; ++c)
        {
            const float x = pr->audio_inputs[0].data32[c][i];
            if (x != 0.0f)
            {
                s.held[c] = x;
                s.gain = 1.0f;
                s.step = 0.0f;
            }
            pr->audio_outputs[0].data32[c][i] = x + s.gain * s.held[c];
        }
    }
    return CLAP_PROCESS_CONTINUE_IF_NOT_QUIET;
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t*, const char* id)
{
    for (const auto& desc : kDesc)
    {
        if (std::strcmp(id, desc.id) != 0)
            continue;
        auto* s = new Fx {};
        s->plugin.desc = &desc;
        s->plugin.plugin_data = s;
        s->plugin.init = [](const clap_plugin_t*) { return true; };
        s->plugin.destroy = [](const clap_plugin_t* p) { delete &self(p); };
        s->plugin.activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
        s->plugin.deactivate = [](const clap_plugin_t*) {};
        s->plugin.start_processing = [](const clap_plugin_t*) { return true; };
        s->plugin.stop_processing = [](const clap_plugin_t*) {};
        s->plugin.reset = [](const clap_plugin_t* p) {
            if (p->desc == &kDesc[2])
                self(p).held = {};
        };
        s->plugin.process = process;
        s->plugin.get_extension = [](const clap_plugin_t* p, const char* ext) -> const void* {
            if (std::strcmp(ext, CLAP_EXT_AUDIO_PORTS) == 0)
                return &kPorts;
            if (std::strcmp(ext, CLAP_EXT_NOTE_PORTS) == 0 && p->desc != &kDesc[2])
                return &kNotePorts;
            return nullptr;
        };
        s->plugin.on_main_thread = [](const clap_plugin_t*) {};
        return &s->plugin;
    }
    return nullptr;
}
const clap_plugin_factory_t kFactory {
    [](const clap_plugin_factory_t*) -> std::uint32_t { return static_cast<std::uint32_t>(kDesc.size()); },
    [](const clap_plugin_factory_t*, std::uint32_t i) { return i < kDesc.size() ? &kDesc[i] : nullptr; },
    create};
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION, [](const char*) { return true; }, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
