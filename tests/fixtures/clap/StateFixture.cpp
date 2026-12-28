// A CLAP instrument (test.state.synth) and effect (test.state.effect) whose state is as large as the test asks
// (StateProbe.h), as a plug-in that keeps a recording in its state is. The state is the value of the one knob, Level
// (id 1, 0-1), as 8 bytes, and then bytes that do not depend on it. Both are silent; the effect passes its input on.
#include "StateProbe.h"

#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
ClapStateProbe gProbe;
constexpr clap_id kLevel = 1;

const char* const kSynth[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
const char* const kEffect[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};
const std::array<clap_plugin_descriptor_t, 2> kDesc {{
    {CLAP_VERSION, "test.state.synth", "State (instrument)", "test", "", "", "", "1", "", kSynth},
    {CLAP_VERSION, "test.state.effect", "State (effect)", "test", "", "", "", "1", "", kEffect},
}};

struct Plugin
{
    clap_plugin_t plugin {};
    double level = 0.5;
};
Plugin& self(const clap_plugin_t* p) { return *static_cast<Plugin*>(p->plugin_data); }
bool isEffect(const clap_plugin_t* p) { return p->desc == &kDesc[1]; }

void take(Plugin& s, const clap_input_events_t* in)
{
    for (std::uint32_t i = 0, n = in->size(in); i < n; ++i)
    {
        const auto* h = in->get(in, i);
        if (h->space_id != CLAP_CORE_EVENT_SPACE_ID || h->type != CLAP_EVENT_PARAM_VALUE)
            continue;
        if (const auto& e = reinterpret_cast<const clap_event_param_value_t&>(*h); e.param_id == kLevel)
            s.level = e.value;
    }
}

const clap_plugin_audio_ports_t kPorts {
    [](const clap_plugin_t* p, bool input) -> std::uint32_t { return input && ! isEffect(p) ? 0 : 1; },
    [](const clap_plugin_t* p, std::uint32_t i, bool input, clap_audio_port_info_t* info) {
        if (i != 0 || (input && ! isEffect(p)))
            return false;
        *info = {};
        std::strcpy(info->name, "Main");
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }};
const clap_plugin_note_ports_t kNotePorts {
    [](const clap_plugin_t* p, bool input) -> std::uint32_t { return input && ! isEffect(p) ? 1 : 0; },
    [](const clap_plugin_t* p, std::uint32_t i, bool input, clap_note_port_info_t* info) {
        if (i != 0 || ! input || isEffect(p))
            return false;
        *info = {};
        info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
        std::strcpy(info->name, "Notes");
        return true;
    }};
const clap_plugin_params_t kParams {
    [](const clap_plugin_t*) -> std::uint32_t { return 1; },
    [](const clap_plugin_t*, std::uint32_t i, clap_param_info_t* info) {
        if (i != 0)
            return false;
        *info = {};
        info->id = kLevel;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        std::strcpy(info->name, "Level");
        info->max_value = 1.0;
        info->default_value = 0.5;
        return true;
    },
    [](const clap_plugin_t* p, clap_id id, double* out) { return id == kLevel && (*out = self(p).level, true); },
    [](const clap_plugin_t*, clap_id id, double value, char* out, std::uint32_t n) {
        return id == kLevel && std::snprintf(out, n, "%.3f", value) > 0;
    },
    [](const clap_plugin_t*, clap_id id, const char* text, double* out) {
        return id == kLevel && (*out = std::atof(text), true);
    },
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) { take(self(p), in); }};

const clap_plugin_state_t kState {
    [](const clap_plugin_t* p, const clap_ostream_t* out) {
        ++gProbe.saves;
        if (gProbe.failSaves.load())
            return false;
        std::vector<char> bytes(std::max<std::size_t>(gProbe.stateBytes.load(), sizeof(double)));
        for (std::size_t i = sizeof(double); i < bytes.size(); ++i)
            bytes[i] = static_cast<char>(i * 31 + (i >> 8));
        std::memcpy(bytes.data(), &self(p).level, sizeof(double));
        for (std::size_t at = 0; at < bytes.size();)
        {
            const auto n = out->write(out, bytes.data() + at, std::min<std::size_t>(bytes.size() - at, 64 * 1024));
            if (n <= 0)
                return false;
            at += static_cast<std::size_t>(n);
        }
        return true;
    },
    [](const clap_plugin_t* p, const clap_istream_t* in) {
        std::vector<char> bytes, piece(64 * 1024);
        for (std::int64_t n = 0; (n = in->read(in, piece.data(), piece.size())) > 0;)
            bytes.insert(bytes.end(), piece.begin(), piece.begin() + static_cast<std::ptrdiff_t>(n));
        if (bytes.size() < sizeof(double))
            return false;
        std::memcpy(&self(p).level, bytes.data(), sizeof(double));
        return true;
    }};

clap_process_status process(const clap_plugin_t* p, const clap_process_t* pr)
{
    take(self(p), pr->in_events);
    for (std::uint32_t c = 0; c < 2; ++c)
    {
        auto* out = pr->audio_outputs[0].data32[c];
        if (isEffect(p))
            std::memmove(out, pr->audio_inputs[0].data32[c], pr->frames_count * sizeof(float));
        else
            std::fill_n(out, pr->frames_count, 0.0f);
    }
    return CLAP_PROCESS_CONTINUE;
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t*, const char* id)
{
    for (const auto& desc : kDesc)
    {
        if (std::strcmp(id, desc.id) != 0)
            continue;
        auto* s = new Plugin {};
        s->plugin.desc = &desc;
        s->plugin.plugin_data = s;
        s->plugin.init = [](const clap_plugin_t*) { return true; };
        s->plugin.destroy = [](const clap_plugin_t* p) { delete &self(p); };
        s->plugin.activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
        s->plugin.deactivate = [](const clap_plugin_t*) {};
        s->plugin.start_processing = [](const clap_plugin_t*) { return true; };
        s->plugin.stop_processing = [](const clap_plugin_t*) {};
        s->plugin.reset = [](const clap_plugin_t*) {};
        s->plugin.process = process;
        s->plugin.get_extension = [](const clap_plugin_t* p, const char* ext) -> const void* {
            if (std::strcmp(ext, CLAP_EXT_AUDIO_PORTS) == 0)
                return &kPorts;
            if (std::strcmp(ext, CLAP_EXT_NOTE_PORTS) == 0 && ! isEffect(p))
                return &kNotePorts;
            if (std::strcmp(ext, CLAP_EXT_PARAMS) == 0)
                return &kParams;
            return std::strcmp(ext, CLAP_EXT_STATE) == 0 ? &kState : nullptr;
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
extern "C" CLAP_EXPORT ClapStateProbe* clap_state_probe() { return &gProbe; }
