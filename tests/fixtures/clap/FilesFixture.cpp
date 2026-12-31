// Two silent CLAP instruments whose states name files as those of Foundry and Palette do, under their ids: the WAVs of two
// drums, and one SoundFont or SFZ instrument. Each reads its files when it gets their names, and tells what was in them
// (FilesFixture.h). A name below the folder that its Plugins folder is in is written from there. Its knob is Level (id 1).
#include "FilesFixture.h"

#include <clap/clap.h>
#include <sixteen/sample-menu.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace
{
constexpr clap_id kLevel = 1;
constexpr std::size_t kDrums = 2, kLongest = 1023;
std::string gShared; // with a "/" at its end

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
const std::array<clap_plugin_descriptor_t, 2> kDesc {{
    {CLAP_VERSION, "com.hdslave.foundry", "Files (drums)", "test", "", "", "", "1", "", kFeatures},
    {CLAP_VERSION, "io.github.hdslave.palette", "Files (keys)", "test", "", "", "", "1", "", kFeatures},
}};

struct Plugin
{
    clap_plugin_t plugin {};
    const clap_host_t* host = nullptr;
    double level = 0.5;
    std::array<std::string, kDrums> names, heard;

    bool drums() const { return plugin.desc == &kDesc[0]; }
    void take(std::uint32_t target, std::string name)
    {
        std::ifstream in(name.starts_with('/') ? name : gShared + name, std::ios::binary);
        heard[target].assign(std::istreambuf_iterator<char>(in), {});
        names[target] = std::move(name);
    }
    void pick(std::uint32_t target, std::string_view path)
    {
        take(target, std::string(path.starts_with(gShared) ? path.substr(gShared.size()) : path));
        if (const auto* state = static_cast<const clap_host_state_t*>(host->get_extension(host, CLAP_EXT_STATE)))
            state->mark_dirty(host);
    }
};
Plugin& self(const clap_plugin_t* p) { return *static_cast<Plugin*>(p->plugin_data); }

void put(std::string& out, std::uint64_t value, int bytes)
{
    for (int i = 0; i < bytes; ++i)
        out += static_cast<char>(value >> (8 * i) & 0xFF);
}
std::string stateOf(const Plugin& s)
{
    std::string out;
    std::uint64_t bits = 0;
    std::memcpy(&bits, &s.level, sizeof bits);
    if (! s.drums())
    {
        put(out, 5, 1);
        put(out, 1, 2);
        put(out, kLevel, 4);
        put(out, bits, 8);
        out += "PL";
        put(out, 0, 5);
        put(out, s.names[0].size(), 2);
        return out + s.names[0];
    }
    const auto level = static_cast<float>(s.level);
    std::uint32_t half = 0;
    std::memcpy(&half, &level, sizeof half);
    out = "FNDY";
    put(out, 1, 4);
    put(out, 1, 4);
    put(out, kLevel, 4);
    put(out, half, 4);
    std::string waves;
    std::uint32_t count = 0;
    for (std::size_t i = 0; i < kDrums; ++i)
        if (! s.names[i].empty())
        {
            ++count;
            put(waves, i, 2);
            put(waves, s.names[i].size(), 2);
            waves += s.names[i];
        }
    if (count == 0)
        return out;
    out += "WAVE";
    put(out, 1, 4);
    put(out, count, 4);
    return out + waves;
}
bool load(Plugin& s, std::string_view in)
{
    const auto number = [&in](std::size_t bytes) {
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < bytes && i < in.size(); ++i)
            value |= std::uint64_t {static_cast<unsigned char>(in[i])} << (8 * i);
        in.remove_prefix(std::min(bytes, in.size()));
        return value;
    };
    const auto name = [&](std::size_t bytes) {
        std::string out(in.substr(0, bytes));
        in.remove_prefix(out.size());
        return out;
    };
    s.names = s.heard = {};
    if (! s.drums())
    {
        if (number(1) != 5 || number(2) != 1 || number(4) != kLevel)
            return false;
        const auto bits = number(8);
        std::memcpy(&s.level, &bits, sizeof s.level);
        (void) number(7);
        const auto length = number(2);
        if (length != in.size() || length > kLongest)
            return false;
        if (length > 0)
            s.take(0, name(length));
        return true;
    }
    if (! in.starts_with("FNDY") || in.size() < 20)
        return false;
    in.remove_prefix(16);
    const auto bits = static_cast<std::uint32_t>(number(4));
    float level = 0.0f;
    std::memcpy(&level, &bits, sizeof level);
    s.level = static_cast<double>(level);
    if (in.empty())
        return true;
    in.remove_prefix(8);
    for (auto count = number(4); count > 0; --count)
    {
        const auto drum = static_cast<std::uint32_t>(number(2));
        const auto length = number(2);
        if (drum >= kDrums || length == 0 || length > in.size() || length > kLongest)
            return false;
        s.take(drum, name(length));
    }
    return true;
}

void take(Plugin& s, const clap_input_events_t* in)
{
    for (std::uint32_t i = 0, n = in->size(in); i < n; ++i)
        if (const auto* h = in->get(in, i); h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE)
            s.level = reinterpret_cast<const clap_event_param_value_t&>(*h).value;
}

const clap_plugin_audio_ports_t kPorts {
    [](const clap_plugin_t*, bool input) -> std::uint32_t { return input ? 0 : 1; },
    [](const clap_plugin_t*, std::uint32_t i, bool input, clap_audio_port_info_t* info) {
        if (i != 0 || input)
            return false;
        *info = {};
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->port_type = CLAP_PORT_STEREO;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }};
const clap_plugin_note_ports_t kNotePorts {
    [](const clap_plugin_t*, bool input) -> std::uint32_t { return input ? 1 : 0; },
    [](const clap_plugin_t*, std::uint32_t i, bool input, clap_note_port_info_t* info) {
        if (i != 0 || ! input)
            return false;
        *info = {};
        info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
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
    [](const clap_plugin_t*, clap_id, const char*, double*) { return false; },
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) { take(self(p), in); }};
const clap_plugin_state_t kState {
    [](const clap_plugin_t* p, const clap_ostream_t* out) {
        const auto bytes = stateOf(self(p));
        return out->write(out, bytes.data(), bytes.size()) == static_cast<std::int64_t>(bytes.size());
    },
    [](const clap_plugin_t* p, const clap_istream_t* in) {
        std::string bytes(64 * 1024, '\0');
        const auto n = in->read(in, bytes.data(), bytes.size());
        return n > 0 && load(self(p), std::string_view(bytes).substr(0, static_cast<std::size_t>(n)));
    }};
const sixteen_plugin_sample_menu_t kMenu {
    sizeof(sixteen_plugin_sample_menu_t), SIXTEEN_SAMPLE_MENU_VERSION,
    [](const clap_plugin_t* p, std::uint32_t target, const char* path, char*, std::uint32_t) {
        self(p).pick(target, path);
        return true;
    },
    nullptr};
const FilesIntrospect kIntrospect {
    [](const clap_plugin_t* p, std::uint32_t target) { return self(p).heard[target].c_str(); },
    [](const clap_plugin_t* p, std::uint32_t target, const char* path) { self(p).pick(target, path); },
    [](const clap_plugin_t* p, std::uint32_t target) {
        const auto* host = self(p).host;
        const auto& name = self(p).names[target];
        const auto path = name.empty() || name.starts_with('/') ? name : gShared + name;
        const sixteen_sample_request_t request {
            sizeof(sixteen_sample_request_t), SIXTEEN_SAMPLE_MENU_VERSION, target, "FILE", path.c_str(), nullptr};
        const auto* menu =
            static_cast<const sixteen_host_sample_menu_t*>(host->get_extension(host, SIXTEEN_EXT_SAMPLE_MENU_HOST));
        return menu != nullptr && menu->open(host, &request);
    },
    [](const clap_plugin_t* p) {
        for (std::uint32_t i = 0; i < kDrums; ++i)
            if (! self(p).names[i].empty())
                self(p).take(i, self(p).names[i]);
    }};

clap_process_status process(const clap_plugin_t* p, const clap_process_t* pr)
{
    take(self(p), pr->in_events);
    for (std::uint32_t c = 0; c < 2; ++c)
        std::memset(pr->audio_outputs[0].data32[c], 0, pr->frames_count * sizeof(float));
    return CLAP_PROCESS_CONTINUE;
}

const void* extension(const clap_plugin_t*, const char* id)
{
    const auto is = [id](const char* other) { return std::strcmp(id, other) == 0; };
    return is(CLAP_EXT_AUDIO_PORTS)       ? static_cast<const void*>(&kPorts)
           : is(CLAP_EXT_NOTE_PORTS)      ? static_cast<const void*>(&kNotePorts)
           : is(CLAP_EXT_PARAMS)          ? static_cast<const void*>(&kParams)
           : is(CLAP_EXT_STATE)           ? static_cast<const void*>(&kState)
           : is(SIXTEEN_EXT_SAMPLE_MENU)  ? static_cast<const void*>(&kMenu)
           : is(FILES_EXT_INTROSPECT)     ? static_cast<const void*>(&kIntrospect)
                                          : nullptr;
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id)
{
    for (const auto& desc : kDesc)
        if (std::strcmp(id, desc.id) == 0)
        {
            auto* s = new Plugin {};
            s->host = host;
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
            s->plugin.get_extension = extension;
            s->plugin.on_main_thread = [](const clap_plugin_t*) {};
            return &s->plugin;
        }
    return nullptr;
}
const clap_plugin_factory_t kFactory {
    [](const clap_plugin_factory_t*) -> std::uint32_t { return static_cast<std::uint32_t>(kDesc.size()); },
    [](const clap_plugin_factory_t*, std::uint32_t i) { return i < kDesc.size() ? &kDesc[i] : nullptr; }, create};

bool begin(const char* path)
{
    const std::string_view all(path);
    const auto at = all.rfind("/Plugins/");
    gShared = at == std::string_view::npos ? "/nowhere/" : std::string(all.substr(0, at + 1));
    return true;
}
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    begin,
    [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
