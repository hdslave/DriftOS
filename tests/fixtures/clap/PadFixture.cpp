// A CLAP plug-in with an XY pad on its org.sixteen.screen/2 screen, for the host's MOTION RECORD and touch tests
// (PadIntrospect.h: its parameters, what it got, how a test drives it).
//
// Descriptors: test.pad (an instrument), test.pad.fx (an effect: its input, scaled). A touch on the 100 x 100 canvas
// moves X (x / 99) and Y (y / 99 of its range) the way sp16plugins asks for: the audio thread reports
// PARAM_GESTURE_BEGIN at the touch down, a PARAM_VALUE per move and PARAM_GESTURE_END at the release, through process()
// or the flush it requests. X and Y go together: both axes in one touch. The instrument's output is X on the left and
// Y / 10 on the right, always, so a render shows what its parameters did. State: the four values.
#include "PadIntrospect.h"

#include <clap/clap.h>
#include <sixteen/screen.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace
{
const char* const kInstrument[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, nullptr};
const char* const kEffect[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};
const clap_plugin_descriptor_t kDesc[] = {
    {.clap_version = CLAP_VERSION, .id = "test.pad", .name = "Pad", .vendor = "test", .features = kInstrument},
    {.clap_version = CLAP_VERSION, .id = "test.pad.fx", .name = "Pad FX", .vendor = "test", .features = kEffect}};

constexpr int kParams = PadIntrospect::kParams;
constexpr int kCanvas = 100;
struct ParamDef
{
    const char* name;
    double max, def;
    bool stepped;
};
constexpr ParamDef kParamDefs[kParams] = {
    {"X", 1.0, 0.5, false}, {"Y", 10.0, 5.0, false}, {"Mode", 3.0, 0.0, true}, {"Drift", 1.0, 0.0, false}};

struct Plugin
{
    const clap_host_t* host = nullptr;
    bool effect = false;
    PadIntrospect pad;
    // The screen's input for the audio side (one writer: the main thread; one reader: process() or a flush).
    struct Move
    {
        int param = 0;
        std::uint16_t type = 0; // CLAP_EVENT_PARAM_GESTURE_BEGIN / PARAM_VALUE / PARAM_GESTURE_END
        double value = 0.0;
    };
    std::array<Move, 1024> moves {};
    std::atomic<std::size_t> written {0}, read {0};
    std::array<bool, kParams> touched {}; // the gestures it has reported as open (audio side)

    void push(int param, std::uint16_t type, double value = 0.0)
    {
        const auto w = written.load();
        if (w - read.load() < moves.size())
        {
            moves[w % moves.size()] = {param, type, value};
            written = w + 1;
        }
    }
};
Plugin& self(const clap_plugin_t* p)
{
    return *static_cast<Plugin*>(p->plugin_data);
}

void send(const clap_output_events_t* out, int param, std::uint16_t type, double value, std::uint32_t flags = 0)
{
    if (type != CLAP_EVENT_PARAM_VALUE)
    {
        clap_event_param_gesture_t g {};
        g.header = {sizeof g, 0, CLAP_CORE_EVENT_SPACE_ID, type, flags};
        g.param_id = PadIntrospect::id(param);
        out->try_push(out, &g.header);
        return;
    }
    clap_event_param_value_t v {};
    v.header = {sizeof v, 0, CLAP_CORE_EVENT_SPACE_ID, type, flags};
    v.param_id = PadIntrospect::id(param);
    v.note_id = v.port_index = v.channel = v.key = -1;
    v.value = value;
    out->try_push(out, &v.header);
}

void exchange(Plugin& pl, const clap_input_events_t* in, const clap_output_events_t* out, double beats, bool processing)
{
    auto& pad = pl.pad;
    std::array<int, kParams> got {};
    for (std::uint32_t i = 0; in != nullptr && i < in->size(in); ++i)
    {
        const auto* e = in->get(in, i);
        if (e->space_id != CLAP_CORE_EVENT_SPACE_ID || e->type != CLAP_EVENT_PARAM_VALUE)
            continue;
        const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
        const int k = static_cast<int>(v->param_id) - 1;
        if (k < 0 || k >= kParams)
            continue;
        const auto n = static_cast<std::size_t>(k);
        pad.values[n] = v->value;
        if (const auto at = pad.count[n].load(); at < PadIntrospect::kHeard)
        {
            pad.heard[n][at] = {v->value, beats};
            pad.count[n] = at + 1;
        }
        ++got[n];
        if (pl.touched[n])
            ++pad.whileTouched;
        if (pad.echo && out != nullptr)
            send(out, k, CLAP_EVENT_PARAM_VALUE, v->value);
        if (k == pad.springs && v->value != 0.0)
        {
            pad.values[n] = 0.0;
            if (out != nullptr)
                send(out, k, CLAP_EVENT_PARAM_VALUE, 0.0);
        }
    }
    if (processing)
        pad.mostInBlock = std::max(pad.mostInBlock.load(), *std::max_element(got.begin(), got.end()));
    if (out == nullptr)
        return;
    for (auto r = pl.read.load(); r != pl.written.load(); pl.read = ++r)
    {
        const auto& m = pl.moves[r % pl.moves.size()];
        const auto n = static_cast<std::size_t>(m.param);
        if (m.type == CLAP_EVENT_PARAM_VALUE)
            pad.values[n] = m.value;
        else
            pl.touched[n] = m.type == CLAP_EVENT_PARAM_GESTURE_BEGIN;
        send(out, m.param, m.type, m.value);
    }
    if (const int k = pad.report.exchange(-1); k >= 0)
    {
        pad.values[static_cast<std::size_t>(k)] = pad.reportValue.load();
        send(out, k, CLAP_EVENT_PARAM_VALUE, pad.reportValue, pad.reportFlags);
    }
}

const clap_plugin_params_t kParamsExt {
    .count = [](const clap_plugin_t*) -> std::uint32_t { return kParams; },
    .get_info =
        [](const clap_plugin_t*, std::uint32_t i, clap_param_info_t* info)
    {
        if (i >= static_cast<std::uint32_t>(kParams))
            return false;
        const auto& d = kParamDefs[i];
        *info = {};
        info->id = PadIntrospect::id(static_cast<int>(i));
        std::snprintf(info->name, sizeof info->name, "%s", d.name);
        info->max_value = d.max;
        info->default_value = d.def;
        info->flags = CLAP_PARAM_IS_AUTOMATABLE;
        if (d.stepped)
            info->flags |= CLAP_PARAM_IS_STEPPED;
        return true;
    },
    .get_value =
        [](const clap_plugin_t* p, clap_id id, double* value)
    {
        if (id < 1 || id > static_cast<clap_id>(kParams))
            return false;
        *value = self(p).pad.values[id - 1];
        return true;
    },
    .value_to_text = nullptr,
    .text_to_value = nullptr,
    .flush = [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
    { exchange(self(p), in, out, -1.0, false); }};

const clap_plugin_state_t kState {
    [](const clap_plugin_t* p, const clap_ostream_t* out)
    {
        std::array<double, kParams> v {};
        std::copy(self(p).pad.values.begin(), self(p).pad.values.end(), v.begin());
        return out->write(out, v.data(), sizeof v) == static_cast<std::int64_t>(sizeof v);
    },
    [](const clap_plugin_t* p, const clap_istream_t* in)
    {
        std::array<double, kParams> v {};
        if (in->read(in, v.data(), sizeof v) != static_cast<std::int64_t>(sizeof v))
            return false;
        std::copy(v.begin(), v.end(), self(p).pad.values.begin());
        return true;
    }};

const sixteen_plugin_screen_t kScreen {
    sizeof(sixteen_plugin_screen_t),
    SIXTEEN_SCREEN_VERSION,
    [](const void*, std::uint16_t* w, std::uint16_t* h)
    {
        *w = *h = kCanvas;
        return true;
    },
    [](const void*, std::uint16_t, std::uint16_t) {},
    [](const void*) {},
    [](const void*, const sixteen_screen_surface_t* s, bool, sixteen_screen_rect_t* dirty, std::uint32_t) -> std::uint32_t
    {
        for (std::uint32_t y = 0; y < s->height; ++y)
            std::fill_n(s->pixels + y * s->stride, s->width, 0xff204060u);
        dirty[0] = {0, 0, s->width, s->height};
        return 1;
    },
    [](const void* p, std::int32_t phase, std::int32_t x, std::int32_t y)
    {
        auto& pl = self(static_cast<const clap_plugin_t*>(p));
        const int at[] = {x, y};
        for (int k = PadIntrospect::X; k <= PadIntrospect::Y; ++k)
        {
            if (phase == SIXTEEN_TOUCH_DOWN)
                pl.push(k, CLAP_EVENT_PARAM_GESTURE_BEGIN);
            if (phase == SIXTEEN_TOUCH_UP)
            {
                if (! pl.pad.loseEnds)
                    pl.push(k, CLAP_EVENT_PARAM_GESTURE_END);
                continue;
            }
            pl.push(k, CLAP_EVENT_PARAM_VALUE, std::clamp(at[k], 0, kCanvas - 1) * kParamDefs[k].max / (kCanvas - 1));
        }
        if (const auto* host = static_cast<const clap_host_params_t*>(pl.host->get_extension(pl.host, CLAP_EXT_PARAMS)))
            host->request_flush(pl.host);
        return true;
    },
    nullptr,
    nullptr};

const clap_plugin_audio_ports_t kPorts {
    [](const clap_plugin_t* p, bool input) -> std::uint32_t { return ! input || self(p).effect ? 1 : 0; },
    [](const clap_plugin_t* p, std::uint32_t i, bool input, clap_audio_port_info_t* info)
    {
        if (i != 0 || (input && ! self(p).effect))
            return false;
        *info = {};
        info->flags = CLAP_AUDIO_PORT_IS_MAIN;
        info->channel_count = 2;
        info->in_place_pair = CLAP_INVALID_ID;
        return true;
    }};

const void* getExtension(const clap_plugin_t* p, const char* id)
{
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
        return &kParamsExt;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)
        return &kState;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0)
        return &kPorts;
    if (std::strcmp(id, SIXTEEN_EXT_SCREEN) == 0)
        return &kScreen;
    return std::strcmp(id, PAD_EXT_INTROSPECT) == 0 ? &self(p).pad : nullptr;
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id)
{
    for (const auto& d : kDesc)
        if (std::strcmp(id, d.id) == 0)
        {
            auto* pl = new Plugin();
            pl->host = host;
            pl->effect = &d == &kDesc[1];
            auto* p = new clap_plugin_t();
            p->desc = &d;
            p->plugin_data = pl;
            p->init = [](const clap_plugin_t*) { return true; };
            p->destroy = [](const clap_plugin_t* q)
            {
                delete static_cast<Plugin*>(q->plugin_data);
                delete q;
            };
            p->activate = [](const clap_plugin_t*, double, std::uint32_t, std::uint32_t) { return true; };
            p->deactivate = [](const clap_plugin_t*) {};
            p->start_processing = [](const clap_plugin_t*) { return true; };
            p->stop_processing = [](const clap_plugin_t*) {};
            p->reset = [](const clap_plugin_t*) {};
            p->process = [](const clap_plugin_t* q, const clap_process_t* pr) -> clap_process_status
            {
                auto& me = self(q);
                const auto* t = pr->transport;
                const bool beats = t != nullptr && (t->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0;
                exchange(me, pr->in_events, pr->out_events,
                         beats ? static_cast<double>(t->song_pos_beats) / static_cast<double>(CLAP_BEATTIME_FACTOR) : -1.0,
                         true);
                ++me.pad.blocks;
                for (std::uint32_t c = 0; c < 2; ++c)
                {
                    const auto level = static_cast<float>(c == 0 ? me.pad.values[PadIntrospect::X].load()
                                                                 : me.pad.values[PadIntrospect::Y].load() / 10.0);
                    auto* out = pr->audio_outputs[0].data32[c];
                    for (std::uint32_t i = 0; i < pr->frames_count; ++i)
                        out[i] = me.effect ? pr->audio_inputs[0].data32[c][i] * level : level;
                }
                return me.effect ? CLAP_PROCESS_SLEEP : CLAP_PROCESS_CONTINUE;
            };
            p->get_extension = getExtension;
            p->on_main_thread = [](const clap_plugin_t*) {};
            return p;
        }
    return nullptr;
}

const clap_plugin_factory_t kFactory = {[](const clap_plugin_factory_t*) -> std::uint32_t { return 2; },
                                        [](const clap_plugin_factory_t*, std::uint32_t i)
                                        { return i < 2 ? &kDesc[i] : nullptr; }, create};
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION, [](const char*) { return true; }, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
