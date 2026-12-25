// A CLAP instrument with Slink's id and the parameters EXPORT TO PIANO ROLL reads (app/views/track/SlinkReader.h),
// silent and without a state extension. Its line is eight steps from C2 upwards, every one gated; the second is
// accented and the third slides. A pitch parameter is an edit on top of the line, named by its text, as Slink's is.
#include <clap/clap.h>

#include <array>
#include <cstdio>
#include <cstring>

namespace
{
constexpr clap_id kFirstStep = 0x1600;
constexpr int kSteps = 32, kLanes = 4, kSettings = 8;
struct Param
{
    clap_id id;
    const char* name;
    double min, max, def;
    bool stepped;
};
constexpr Param kParams[kSettings] = {
    {8, "Slide", 0, 1, 1, true},          {13, "Scale", 0, 127, 24, true},
    {16, "Steps", 1, 32, 8, true},        {18, "Clock Div", 0, 9, 5, true},
    {19, "Reset", 0, 5, 0, true},         {20, "Mode", 0, 1, 0, true},
    {22, "Swing", 0.5, 0.75, 0.5, false}, {23, "Gate", 0.1, 0.95, 0.5, false}};
constexpr int kCount = kSettings + kSteps * kLanes;

struct Slink
{
    clap_plugin_t plugin {};
    std::array<double, kCount> values {};
};
Slink& self(const clap_plugin_t* p) { return *static_cast<Slink*>(p->plugin_data); }

int indexOf(clap_id id)
{
    for (int k = 0; k < kSettings; ++k)
        if (kParams[k].id == id)
            return k;
    return id >= kFirstStep && id < kFirstStep + kSteps * kLanes ? kSettings + static_cast<int>(id - kFirstStep) : -1;
}
double defaultOf(int k)
{
    if (k < kSettings)
        return kParams[k].def;
    const int step = (k - kSettings) / kLanes, lane = (k - kSettings) % kLanes;
    return lane == 1 || (lane == 2 && step == 1) || (lane == 3 && step == 2) ? 1 : 0;
}
void apply(const clap_plugin_t* p, const clap_input_events_t* in)
{
    for (std::uint32_t k = 0; k < in->size(in); ++k)
        if (const auto* e = in->get(in, k);
            e->space_id == CLAP_CORE_EVENT_SPACE_ID && e->type == CLAP_EVENT_PARAM_VALUE)
        {
            const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
            if (const int at = indexOf(v->param_id); at >= 0)
                self(p).values[static_cast<std::size_t>(at)] = v->value;
        }
}

const clap_plugin_params_t kParamsExt = {
    [](const clap_plugin_t*) -> std::uint32_t { return kCount; },
    [](const clap_plugin_t*, std::uint32_t k, clap_param_info_t* info)
    {
        if (k >= kCount)
            return false;
        *info = {};
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        const int at = static_cast<int>(k);
        info->default_value = defaultOf(at);
        if (at < kSettings)
        {
            info->id = kParams[k].id;
            info->min_value = kParams[k].min;
            info->max_value = kParams[k].max;
            if (kParams[k].stepped)
                info->flags |= CLAP_PARAM_IS_STEPPED;
            std::snprintf(info->name, sizeof info->name, "%s", kParams[k].name);
            return true;
        }
        info->id = kFirstStep + static_cast<clap_id>(at - kSettings);
        info->min_value = (at - kSettings) % kLanes == 0 ? -127 : 0;
        info->max_value = (at - kSettings) % kLanes == 0 ? 127 : 1;
        info->flags |= CLAP_PARAM_IS_STEPPED;
        std::snprintf(info->name, sizeof info->name, "Step %d.%d", (at - kSettings) / kLanes + 1,
                      (at - kSettings) % kLanes);
        return true;
    },
    [](const clap_plugin_t* p, clap_id id, double* value)
    {
        const int at = indexOf(id);
        if (at >= 0)
            *value = self(p).values[static_cast<std::size_t>(at)];
        return at >= 0;
    },
    [](const clap_plugin_t*, clap_id id, double value, char* text, std::uint32_t size)
    {
        constexpr const char* keys[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
        const int at = indexOf(id) - kSettings;
        if (at >= 0 && at % kLanes == 0)
        {
            const int key = 36 + at / kLanes + static_cast<int>(value);
            return std::snprintf(text, size, "%s%d", keys[key % 12], key / 12 - 1) > 0;
        }
        return std::snprintf(text, size, "%g", value) > 0;
    },
    [](const clap_plugin_t*, clap_id, const char*, double*) { return false; },
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) { apply(p, in); }};

const clap_plugin_audio_ports_t kAudio = {
    [](const clap_plugin_t*, bool input) -> std::uint32_t { return input ? 0 : 1; },
    [](const clap_plugin_t*, std::uint32_t k, bool input, clap_audio_port_info_t* info)
    {
        if (input || k != 0)
            return false;
        *info = {};
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }};
const clap_plugin_note_ports_t kNotes = {
    [](const clap_plugin_t*, bool input) -> std::uint32_t { return input ? 1 : 0; },
    [](const clap_plugin_t*, std::uint32_t k, bool input, clap_note_port_info_t* info)
    {
        if (! input || k != 0)
            return false;
        *info = {};
        info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
        return true;
    }};

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
const clap_plugin_descriptor_t kDesc = {.clap_version = CLAP_VERSION,
                                        .id = "com.hdslave.tb-mpc-3-p-0",
                                        .name = "Slink fixture",
                                        .vendor = "test",
                                        .features = kFeatures};

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t*, const char* id)
{
    if (std::strcmp(id, kDesc.id) != 0)
        return nullptr;
    auto* slink = new Slink();
    for (int k = 0; k < kCount; ++k)
        slink->values[static_cast<std::size_t>(k)] = defaultOf(k);
    auto& p = slink->plugin;
    p.desc = &kDesc;
    p.plugin_data = slink;
    p.init = [](const clap_plugin_t*) { return true; };
    p.destroy = [](const clap_plugin_t* q) { delete &self(q); };
    p.activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
    p.deactivate = [](const clap_plugin_t*) {};
    p.start_processing = [](const clap_plugin_t*) { return true; };
    p.stop_processing = [](const clap_plugin_t*) {};
    p.reset = [](const clap_plugin_t*) {};
    p.process = [](const clap_plugin_t* q, const clap_process_t* pr) -> clap_process_status
    {
        apply(q, pr->in_events);
        for (std::uint32_t c = 0; c < 2; ++c)
            std::memset(pr->audio_outputs[0].data32[c], 0, pr->frames_count * sizeof(float));
        return CLAP_PROCESS_SLEEP;
    };
    p.get_extension = [](const clap_plugin_t*, const char* ext) -> const void*
    {
        if (std::strcmp(ext, CLAP_EXT_PARAMS) == 0)
            return &kParamsExt;
        if (std::strcmp(ext, CLAP_EXT_AUDIO_PORTS) == 0)
            return &kAudio;
        return std::strcmp(ext, CLAP_EXT_NOTE_PORTS) == 0 ? &kNotes : nullptr;
    };
    p.on_main_thread = [](const clap_plugin_t*) {};
    return &p;
}
const clap_plugin_factory_t kFactory = {[](const clap_plugin_factory_t*) -> std::uint32_t { return 1; },
                                        [](const clap_plugin_factory_t*, std::uint32_t k)
                                        { return k == 0 ? &kDesc : nullptr; }, create};
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION, [](const char*) { return true; }, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
