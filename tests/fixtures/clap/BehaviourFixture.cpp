// A CLAP bundle that reports what the host does (FixtureIntrospect.h), for the host's lifecycle, thread, note
// dialect, tail, latency, restart, timer, parameter and state tests.
//
// Descriptors: test.synth.clap (note port: CLAP dialect), test.synth.midi (MIDI dialect only), test.synth.both
// (CLAP + MIDI, CLAP preferred), test.synth.nonotes (no note port), test.synth.sequencer (CLAP notes, and a sequencer
// of its own), test.synth.transpose (the same, and org.sixteen.transpose/1). One mono voice: while a note is held the
// output is velocity × 0.5 (L) and × 0.25 (R) from the note's frame on (sample-accurate), after the note off half of
// that for releaseFrames, then silence and (sendNoteEnd) a NOTE_END. Gain (id 1, 0–2) multiplies it. A note on also
// outputs the value of "Velocity" (id 5, read-only) as a parameter event. Setting "Restart" (id 2) to 1 calls
// host->request_restart from process().
//
// test.synth.sequencer plays 16 sixteenths of its own while the host plays, no note needed: step k (0–15) at level
// (k + 1) / 32 (× 0.5 L, × 0.25 R, × Gain; a held note plays over it). It counts them from PLAY, as a sequencer that
// restarts at PLAY does, or from the song position (FixtureIntrospect::sequenceCount). Its "Seed" (id 6) is in its
// state; with seedEveryBar it takes a new one at every bar line it plays past and reports it, as a generative
// sequencer reports the seed it chose: derived (CLAP_EVENT_DONT_RECORD) or as an edit (seedDerived). Its "Mode" (id 7)
// reads Sequence or Notes; in Notes it plays only what it is sent. It is not in the state.
//
// test.synth.transpose adds the transpose it is given to each note's key (FixtureIntrospect::lastPitch; at a note on)
// and to its sequencer's levels (step k at (k + 1 + transpose) / 32, from the block it is given in). activate() and
// reset() drop it (0), and a process() before the next set_transpose counts as one it was not told for.
// transposeFault offers a struct a host must refuse.
//
// test.tracks listens to tracks (org.sixteen.track-input/1), as an instrument and as an effect: it outputs the sum of
// its main input (port 0; silent for an instrument), a stereo and a mono input (ports 1 and 2), and asks for the tracks
// FixtureIntrospect::wantTrack on those two. tracksFault offers a struct a host must refuse.
//
// Presets (preset-discovery + preset-load): a FILE location, $FIXTURE_PRESET_DIR, of "*.tsyp" text files with the
// lines name=<name>, plugin=<id> (optional) and gain=<value>; loading one sets Gain.
//
// clap.render: takes either mode (no hard real-time need) and reports the last one set (FixtureIntrospect::renderMode).
// allocateInProcess: process() allocates on the heap, as CLAP's offline mode allows (counted per mode).
#include "FixtureIntrospect.h"

#include <clap/clap.h>
#include <sixteen/audio-input.h>
#include <sixteen/track-input.h>
#include <sixteen/transpose.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>

namespace
{
FixtureIntrospect gInfo;

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, nullptr};
enum Kind
{
    ClapNotes, MidiNotes, BothNotes, NoNotes, Sequencer, Transposer, LiveClap, LiveMidi, LiveNoNotes, Tracks, Kinds
};
const char* const kLive[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};
const clap_plugin_descriptor_t kDesc[Kinds] = {
    {.clap_version = CLAP_VERSION, .id = "test.synth.clap", .name = "Synth (CLAP notes)", .vendor = "test",
     .version = "1.2.3-sp16.4", .description = "A test synth\twith CLAP notes\nand a second line",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.midi", .name = "Synth (MIDI notes)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.both", .name = "Synth (both)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.nonotes", .name = "Synth (no notes)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.sequencer", .name = "Synth (own sequencer)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.synth.transpose", .name = "Synth (own transpose)", .vendor = "test",
     .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.live.clap", .name = "Live stereo", .features = kLive},
    {.clap_version = CLAP_VERSION, .id = "test.live.midi", .name = "Live mono", .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.live.nonotes", .name = "Live without note input", .features = kFeatures},
    {.clap_version = CLAP_VERSION, .id = "test.tracks", .name = "Track listener", .vendor = "test", .features = kLive},
};

constexpr clap_id kGain = 1, kRestart = 2, kVelocity = 5, kSeed = 6, kMode = 7;

struct Synth
{
    const clap_host_t* host = nullptr;
    const clap_host_thread_check_t* threads = nullptr;
    const clap_host_timer_support_t* timers = nullptr;
    Kind kind = ClapNotes;
    std::uint32_t source = SIXTEEN_INPUT_NONE;
    double gain = 1.0, restart = 0.0, velocityOut = 0.0, mode = 0.0;
    bool held = false;
    int release = 0;      // frames of release left
    float level = 0.0f;
    std::int32_t noteId = -1;
    std::int16_t key = -1;
    bool endPending = false;
    bool offline = false; // clap.render's mode
    clap_id timer = CLAP_INVALID_ID;
    std::uint32_t outputChannels = 2;
    unsigned playingBlocks = 0;
    // test.synth.sequencer
    double rate = 44100.0, seed = 0.0;
    std::uint64_t played = 0; // frames since PLAY
    bool wasPlaying = false;
    std::int64_t bar = 0; // the bar its last frame played in
    // test.synth.transpose
    bool active = false, told = false; // told: set_transpose came since the last activate() or reset()
    int transpose = 0;
    bool tracksTold = false; // test.tracks: set_tracks came since the last activate()
};
std::atomic<float*> gScratch{nullptr}; // allocateInProcess's block (kept where the compiler cannot elide it)

Synth& self(const clap_plugin_t* p) { return *static_cast<Synth*>(p->plugin_data); }
bool isLive(const Synth& s) { return s.kind >= LiveClap && s.kind <= LiveNoNotes; }

void expectMain(const Synth& s)
{
    if (s.threads != nullptr && ! s.threads->is_main_thread(s.host))
        ++gInfo.wrongThread;
}
void expectAudio(const Synth& s)
{
    if (s.threads != nullptr && ! s.threads->is_audio_thread(s.host))
        ++gInfo.wrongThread;
}

// ---- params ----
std::uint32_t paramCount(const clap_plugin_t* p)
{
    return self(p).kind == Sequencer ? 5 : 3;
}
bool paramInfo(const clap_plugin_t* p, std::uint32_t i, clap_param_info_t* info)
{
    if (i >= paramCount(p))
        return false;
    *info = {};
    switch (i)
    {
        case 0:
            info->id = kGain;
            std::strcpy(info->name, "Gain");
            info->max_value = 2.0;
            info->default_value = 1.0;
            info->flags = CLAP_PARAM_IS_AUTOMATABLE;
            info->cookie = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + kGain));
            return true;
        case 1:
            info->id = kRestart;
            std::strcpy(info->name, "Restart");
            info->max_value = 1.0;
            info->flags = CLAP_PARAM_IS_STEPPED;
            info->cookie = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + kRestart));
            return true;
        case 2:
            info->id = kVelocity;
            std::strcpy(info->name, "Velocity");
            info->max_value = 1.0;
            info->flags = CLAP_PARAM_IS_READONLY;
            info->cookie = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + kVelocity));
            return true;
        case 3:
            info->id = kSeed;
            std::strcpy(info->name, "Seed");
            info->max_value = 1.0e6;
            info->flags = CLAP_PARAM_IS_STEPPED;
            info->cookie = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + kSeed));
            return true;
        case 4:
            info->id = kMode;
            std::strcpy(info->name, "Mode");
            info->max_value = 1.0;
            info->flags = CLAP_PARAM_IS_STEPPED;
            info->cookie = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + kMode));
            return true;
        default: return false;
    }
}
bool paramValue(const clap_plugin_t* p, clap_id id, double* v)
{
    auto& s = self(p);
    switch (id)
    {
        case kGain: *v = s.gain; return true;
        case kRestart: *v = s.restart; return true;
        case kVelocity: *v = s.velocityOut; return true;
        case kSeed:
            *v = s.seed;
            return s.kind == Sequencer;
        case kMode:
            *v = s.mode;
            return s.kind == Sequencer;
        default: return false;
    }
}
bool valueToText(const clap_plugin_t*, clap_id id, double v, char* out, std::uint32_t size)
{
    if (id == kMode)
    {
        std::snprintf(out, size, "%s", v < 0.5 ? "Sequence" : "Notes");
        return true;
    }
    if (id != kGain || size < 8)
        return false;
    std::snprintf(out, size, "x%.1f", v);
    return true;
}

void applyEvent(const clap_plugin_t* p, const clap_event_header_t* e, const clap_output_events_t* out)
{
    auto& s = self(p);
    if (e->space_id != CLAP_CORE_EVENT_SPACE_ID)
        return;
    gInfo.lastEventTime = e->time;
    const auto noteOn = [&](std::int16_t key, double vel, std::int32_t id, std::int16_t ch) {
        s.held = true;
        s.level = static_cast<float>(vel);
        s.key = key;
        s.noteId = id;
        s.release = 0;
        gInfo.lastKey = key;
        gInfo.lastPitch = key + s.transpose;
        gInfo.lastNoteId = id;
        gInfo.lastChannel = ch;
        s.velocityOut = vel;
        if (out != nullptr)
        {
            clap_event_param_value_t v {};
            v.header = {sizeof(v), e->time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
            v.param_id = kVelocity;
            v.note_id = -1;
            v.port_index = v.channel = v.key = -1;
            v.value = vel;
            out->try_push(out, &v.header);
        }
    };
    const auto noteOff = [&] {
        if (s.held)
        {
            s.held = false;
            s.release = gInfo.releaseFrames;
            s.endPending = gInfo.sendNoteEnd;
        }
    };
    switch (e->type)
    {
        case CLAP_EVENT_NOTE_ON:
        {
            const auto* n = reinterpret_cast<const clap_event_note_t*>(e);
            ++gInfo.noteOns;
            noteOn(n->key, n->velocity, n->note_id, n->channel);
            break;
        }
        case CLAP_EVENT_NOTE_OFF:
            ++gInfo.noteOffs;
            gInfo.lastOffKey = reinterpret_cast<const clap_event_note_t*>(e)->key;
            gInfo.lastOffNoteId = reinterpret_cast<const clap_event_note_t*>(e)->note_id;
            noteOff();
            break;
        case CLAP_EVENT_NOTE_CHOKE:
            ++gInfo.chokes;
            gInfo.lastOffKey = reinterpret_cast<const clap_event_note_t*>(e)->key;
            gInfo.lastOffNoteId = reinterpret_cast<const clap_event_note_t*>(e)->note_id;
            s.held = false;
            s.release = 0;
            break;
        case CLAP_EVENT_NOTE_EXPRESSION: ++gInfo.expressions; break;
        case CLAP_EVENT_MIDI:
        {
            const auto* m = reinterpret_cast<const clap_event_midi_t*>(e);
            const int st = m->data[0] & 0xf0;
            gInfo.lastMidiStatus = m->data[0];
            gInfo.lastMidiData1 = m->data[1];
            gInfo.lastMidiData2 = m->data[2];
            if (st == 0x90 && m->data[2] > 0)
            {
                ++gInfo.midiNoteOns;
                noteOn(m->data[1], m->data[2] / 127.0, -1, static_cast<std::int16_t>(m->data[0] & 0x0f));
            }
            else if (st == 0x80 || st == 0x90)
            {
                ++gInfo.midiNoteOffs;
                noteOff();
            }
            else if (st == 0xb0)
            {
                ++gInfo.midiCcs;
                if (m->data[1] == 123) // All Notes Off
                    noteOff();
                else if (m->data[1] == 120) // All Sound Off
                {
                    s.held = false;
                    s.release = 0;
                }
            }
            else if (st == 0xe0)
                ++gInfo.midiBends;
            break;
        }
        case CLAP_EVENT_PARAM_VALUE:
        {
            const auto* v = reinterpret_cast<const clap_event_param_value_t*>(e);
            ++gInfo.paramValues;
            gInfo.gesturesBeforeLastValue = gInfo.gestures.load();
            gInfo.lastParamTime = e->time;
            if (v->cookie != reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + v->param_id)))
                ++gInfo.cookieMismatches;
            if (v->param_id == kGain)
                s.gain = v->value;
            if (v->param_id == kSeed)
                s.seed = v->value;
            if (v->param_id == kMode)
                s.mode = v->value;
            if (v->param_id == kRestart)
            {
                s.restart = v->value;
                if (v->value >= 0.5)
                    s.host->request_restart(s.host);
            }
            break;
        }
        case CLAP_EVENT_PARAM_MOD:
        {
            const auto* m = reinterpret_cast<const clap_event_param_mod_t*>(e);
            ++gInfo.paramMods;
            if (m->cookie != reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + m->param_id)))
                ++gInfo.cookieMismatches;
            gInfo.lastModAmount = m->amount;
            gInfo.lastParamTime = e->time;
            break;
        }
        case CLAP_EVENT_PARAM_GESTURE_BEGIN:
        case CLAP_EVENT_PARAM_GESTURE_END: ++gInfo.gestures; break;
        default: break;
    }
}

void flush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
{
    for (std::uint32_t i = 0; in != nullptr && i < in->size(in); ++i)
        applyEvent(p, in->get(in, i), out);
}

const clap_plugin_params_t kParams {paramCount, paramInfo, paramValue, valueToText, nullptr, flush};

// ---- state ----
bool stateSave(const clap_plugin_t* p, const clap_ostream_t* os)
{
    expectMain(self(p));
    const double g = self(p).gain, seed = self(p).seed;
    const char magic[4] = {'T', 'S', 'Y', '1'};
    if (os->write(os, magic, 4) != 4 || os->write(os, &g, sizeof g) != sizeof g)
        return false;
    if (self(p).kind == Sequencer && os->write(os, &seed, sizeof seed) != sizeof seed)
        return false;
    if (! gInfo.stampState)
        return true;
    static std::uint32_t saves = 0; // (main thread) the load reads the gain alone
    ++saves;
    return os->write(os, &saves, sizeof saves) == sizeof saves;
}
bool stateLoad(const clap_plugin_t* p, const clap_istream_t* is)
{
    expectMain(self(p));
    char magic[4] {};
    double g = 0.0;
    if (is->read(is, magic, 4) != 4 || std::memcmp(magic, "TSY1", 4) != 0 || is->read(is, &g, sizeof g) != sizeof g)
        return false;
    double seed = 0.0;
    if (self(p).kind == Sequencer && is->read(is, &seed, sizeof seed) != sizeof seed)
        return false;
    self(p).gain = g;
    self(p).seed = seed;
    return true;
}
const clap_plugin_state_t kState {stateSave, stateLoad};

// ---- ports, note ports, latency, tail, timers ----
std::uint32_t audioCount(const clap_plugin_t* p, bool input)
{
    return input ? (self(p).kind == Tracks ? 3 : isLive(self(p)) ? 2 : 0) : 1;
}
bool audioGet(const clap_plugin_t* p, std::uint32_t i, bool input, clap_audio_port_info_t* info)
{
    if (i >= audioCount(p, input))
        return false;
    *info = {};
    info->id = i;
    std::strcpy(info->name, input ? (i ? "aux" : "input") : "out");
    info->flags = i ? 0 : CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = input ? (self(p).kind == LiveMidi || i == 2 ? 1 : 2) : gInfo.outputChannels.load();
    info->port_type = info->channel_count == 1 ? CLAP_PORT_MONO : CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t kAudio {audioCount, audioGet};

std::uint32_t noteCount(const clap_plugin_t* p, bool input)
{
    const auto kind = self(p).kind;
    return input && kind != NoNotes && kind != LiveNoNotes ? 1 : 0;
}
bool noteGet(const clap_plugin_t* p, std::uint32_t i, bool input, clap_note_port_info_t* info)
{
    if (i != 0 || noteCount(p, input) == 0)
        return false;
    *info = {};
    std::strcpy(info->name, "notes");
    switch (self(p).kind)
    {
        case ClapNotes:
        case Transposer:
        case Sequencer: info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP; break;
        case LiveMidi:
        case MidiNotes: info->supported_dialects = info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI; break;
        default:
            info->supported_dialects = CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
            info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;
            break;
    }
    return true;
}
const clap_plugin_note_ports_t kNotes {noteCount, noteGet};
const clap_plugin_latency_t kLatency {[](const clap_plugin_t*) -> std::uint32_t { return gInfo.latency; }};
const clap_plugin_tail_t kTail {[](const clap_plugin_t*) -> std::uint32_t { return gInfo.tail; }};
const clap_plugin_timer_support_t kTimer {[](const clap_plugin_t*, clap_id) { ++gInfo.timerTicks; }};
const clap_plugin_render_t kRender {[](const clap_plugin_t*) { return false; },
                                    [](const clap_plugin_t* p, clap_plugin_render_mode mode) {
                                        const auto& st = self(p);
                                        if (st.threads != nullptr && ! st.threads->is_main_thread(st.host))
                                            ++gInfo.renderSetsOffMain; // [main-thread]
                                        gInfo.renderMode = mode;
                                        self(p).offline = mode == CLAP_RENDER_OFFLINE;
                                        return true;
                                    }};

const void* FIXTURE_INTROSPECT_PTR = &gInfo;

// ---- presets ----
std::map<std::string, std::string> readPreset(const char* path)
{
    std::map<std::string, std::string> kv;
    std::ifstream f(path);
    for (std::string line; std::getline(f, line);)
        if (const auto eq = line.find('='); eq != std::string::npos)
            kv[line.substr(0, eq)] = line.substr(eq + 1);
    return kv;
}
bool presetLoad(const clap_plugin_t* p, std::uint32_t kind, const char* location, const char*);
const clap_plugin_preset_load_t kPresetLoad {presetLoad};

const void* getExtension(const clap_plugin_t* p, const char* id)
{
    if (isLive(self(p)) && std::strcmp(id, SIXTEEN_EXT_AUDIO_INPUT) == 0)
    {
        static const sixteen_plugin_audio_input_t input {
            sizeof(sixteen_plugin_audio_input_t), SIXTEEN_AUDIO_INPUT_VERSION,
            [](const clap_plugin_t* pl, std::uint32_t source) {
                expectMain(self(pl));
                self(pl).source = source;
            }};
        return &input;
    }
    if (self(p).kind == Transposer && std::strcmp(id, SIXTEEN_EXT_TRANSPOSE) == 0)
    {
        static const auto set = [](const clap_plugin_t* pl, std::int32_t semitones) {
            auto& s = self(pl);
            if (s.active)
                expectAudio(s);
            else
                expectMain(s);
            s.transpose = semitones;
            s.told = true;
            gInfo.transpose = semitones;
            ++gInfo.transposeCalls;
        };
        constexpr auto size = static_cast<std::uint32_t>(sizeof(sixteen_plugin_transpose_t));
        static const sixteen_plugin_transpose_t offered[] = {{size, SIXTEEN_TRANSPOSE_VERSION, set},
                                                             {size, SIXTEEN_TRANSPOSE_VERSION + 1, set},
                                                             {size - 1, SIXTEEN_TRANSPOSE_VERSION, set},
                                                             {size, SIXTEEN_TRANSPOSE_VERSION, nullptr}};
        return &offered[gInfo.transposeFault.load()];
    }
    if (self(p).kind == Tracks && std::strcmp(id, SIXTEEN_EXT_TRACK_INPUT) == 0)
    {
        static const auto set = [](const clap_plugin_t* pl, std::uint32_t count, std::uint32_t own) {
            expectMain(self(pl));
            self(pl).tracksTold = true;
            gInfo.trackCount = static_cast<int>(count);
            gInfo.trackOwn = static_cast<int>(own);
            ++gInfo.trackCalls;
            if (self(pl).active)
                ++gInfo.trackCallsActive;
        };
        static const auto wanted = [](const clap_plugin_t* pl, std::uint32_t port) -> std::uint32_t {
            expectAudio(self(pl));
            ++gInfo.wantedCalls;
            if (port == 0)
                ++gInfo.wantedMain;
            return port == 1 || port == 2 ? gInfo.wantTrack[port - 1].load() : 0u;
        };
        constexpr auto size = static_cast<std::uint32_t>(sizeof(sixteen_plugin_track_input_t));
        static const sixteen_plugin_track_input_t offered[] = {{size, SIXTEEN_TRACK_INPUT_VERSION, set, wanted},
                                                               {size, SIXTEEN_TRACK_INPUT_VERSION + 1, set, wanted},
                                                               {size - 1, SIXTEEN_TRACK_INPUT_VERSION, set, wanted},
                                                               {size, SIXTEEN_TRACK_INPUT_VERSION, nullptr, wanted},
                                                               {size, SIXTEEN_TRACK_INPUT_VERSION, set, nullptr}};
        return &offered[gInfo.tracksFault.load()];
    }
    if (std::strcmp(id, CLAP_EXT_PRESET_LOAD) == 0)
        return &kPresetLoad;
    if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
        return &kParams;
    if (std::strcmp(id, CLAP_EXT_STATE) == 0)
        return &kState;
    if (std::strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0)
        return &kAudio;
    if (std::strcmp(id, CLAP_EXT_NOTE_PORTS) == 0)
        return &kNotes;
    if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)
        return &kLatency;
    if (std::strcmp(id, CLAP_EXT_TAIL) == 0)
        return &kTail;
    if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0)
        return &kTimer;
    if (std::strcmp(id, CLAP_EXT_RENDER) == 0)
        return &kRender;
    if (std::strcmp(id, FIXTURE_EXT_INTROSPECT) == 0)
        return FIXTURE_INTROSPECT_PTR;
    return nullptr;
}

clap_process_status process(const clap_plugin_t* p, const clap_process_t* pr)
{
    auto& s = self(p);
    expectAudio(s);
    ++gInfo.processes;
    if (s.offline && gInfo.failOfflineProcess)
    {
        ++gInfo.offlineFailures;
        return CLAP_PROCESS_ERROR;
    }
    if (s.kind == Transposer && ! s.told)
        ++gInfo.untoldBlocks;
    gInfo.lastFrames = pr->frames_count;
    gInfo.lastSteadyTime = pr->steady_time;
    // An edit of its own (as from its own screen), in a live instance (an offline render's leaves it).
    if (const double g = s.offline ? -1.0 : gInfo.selfGain.exchange(-1.0); g >= 0.0)
    {
        s.gain = g;
        clap_event_param_value_t v {};
        v.header = {sizeof(v), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
        v.param_id = kGain;
        v.note_id = -1;
        v.port_index = v.channel = v.key = -1;
        v.value = g;
        pr->out_events->try_push(pr->out_events, &v.header);
    }
    // A Seed it chose (test.synth.sequencer), reported as derived.
    if (const double sd = s.offline || s.kind != Sequencer ? -1.0 : gInfo.derivedSeed.exchange(-1.0); sd >= 0.0)
    {
        s.seed = sd;
        clap_event_param_value_t v {};
        v.header = {sizeof(v), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE,
                    static_cast<std::uint32_t>(CLAP_EVENT_DONT_RECORD)};
        v.param_id = kSeed;
        v.note_id = -1;
        v.port_index = v.channel = v.key = -1;
        v.value = sd;
        pr->out_events->try_push(pr->out_events, &v.header);
    }
    const bool playing = pr->transport != nullptr && (pr->transport->flags & CLAP_TRANSPORT_IS_PLAYING) != 0;
    if (pr->transport != nullptr)
    {
        gInfo.lastTempo = pr->transport->tempo;
        gInfo.lastPlaying = playing;
    }
    if (pr->audio_outputs_count != 1 || pr->audio_outputs[0].channel_count != s.outputChannels ||
        s.outputChannels == 0 || s.outputChannels > 2)
        return CLAP_PROCESS_ERROR;
    if (gInfo.allocateInProcess) // as CLAP lets a plug-in in offline mode do (and no other)
    {
        gScratch.store(new float[pr->frames_count + 1]);
        delete[] gScratch.exchange(nullptr);
        ++(s.offline ? gInfo.offlineAllocations : gInfo.liveAllocations);
    }
    float* l = pr->audio_outputs[0].data32[0];
    float* r = s.outputChannels == 2 ? pr->audio_outputs[0].data32[1] : nullptr;
    const int rest = gInfo.sequenceRestBlocks.load();
    const bool local = gInfo.localSequence.load();
    if (local)
        s.host->request_process(s.host);
    s.playingBlocks = (playing || local) ? s.playingBlocks + 1 : 0;
    const bool pulse = rest > 0 && s.playingBlocks == static_cast<unsigned>(rest) + 1;
    // Its own sequencer: the sixteenth each frame is in, counted from PLAY or from the song position.
    const bool sequence = ((s.kind == Sequencer && s.mode < 0.5) || s.kind == Transposer) && playing;
    const auto* tr = pr->transport;
    const double tempo =
        tr != nullptr && (tr->flags & CLAP_TRANSPORT_HAS_TEMPO) != 0 && tr->tempo > 0 ? tr->tempo : 120.0;
    const double perStep = s.rate * 15.0 / tempo;
    const double songSteps = tr != nullptr && (tr->flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) != 0
                                 ? 4.0 * static_cast<double>(tr->song_pos_beats) / CLAP_BEATTIME_FACTOR
                                 : 0.0;
    const bool fromSong = gInfo.sequenceCount.load() == 1;
    if (sequence && ! s.wasPlaying)
    {
        s.played = 0;
        if (! s.offline)
        {
            gInfo.sequenceStart = songSteps / 4.0;
            gInfo.sequenceStartFrames = pr->frames_count;
        }
    }
    const auto stepAt = [&](std::uint32_t i)
    {
        const double steps = fromSong ? songSteps + i / perStep : static_cast<double>(s.played + i) / perStep;
        return static_cast<std::int64_t>(std::floor(steps + 1e-9));
    };
    const auto barOf = [](std::int64_t step) { return step >= 0 ? step / 16 : (step - 15) / 16; };
    if (sequence && ! s.wasPlaying)
        s.bar = barOf(stepAt(0));
    s.wasPlaying = sequence;
    const std::uint32_t n = pr->in_events->size(pr->in_events);
    std::uint32_t next = 0;
    for (std::uint32_t i = 0; i < pr->frames_count; ++i)
    {
        while (next < n)
        {
            const auto* e = pr->in_events->get(pr->in_events, next);
            if (e->time > i)
                break;
            applyEvent(p, e, pr->out_events);
            ++next;
        }
        float v = pulse ? 1.0f : gInfo.drone.load();
        if (sequence)
        {
            const auto step = stepAt(i);
            v = static_cast<float>((step % 16 + 16) % 16 + 1 + s.transpose) / 32.0f;
            if (const auto bar = barOf(step); bar != s.bar)
            {
                s.bar = bar;
                if (gInfo.seedEveryBar)
                {
                    s.seed += 1.0;
                    clap_event_param_value_t sv {};
                    sv.header = {sizeof(sv), i, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE,
                                 gInfo.seedDerived ? static_cast<std::uint32_t>(CLAP_EVENT_DONT_RECORD) : 0u};
                    sv.param_id = kSeed;
                    sv.note_id = -1;
                    sv.port_index = sv.channel = sv.key = -1;
                    sv.value = s.seed;
                    pr->out_events->try_push(pr->out_events, &sv.header);
                    if (! s.offline)
                        ++gInfo.liveSeeds;
                }
            }
        }
        if (s.held)
            v = s.level;
        else if (s.release > 0)
        {
            v = 0.5f * s.level;
            if (--s.release == 0 && s.endPending)
            {
                s.endPending = false;
                clap_event_note_t end {};
                end.header = {sizeof(end), i, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_END, 0};
                end.note_id = s.noteId;
                end.port_index = 0;
                end.channel = 0;
                end.key = s.key;
                pr->out_events->try_push(pr->out_events, &end.header);
            }
        }
        if (s.kind == Tracks)
        {
            const auto& main = pr->audio_inputs[0];
            const auto& side = pr->audio_inputs[1];
            const auto& mono = pr->audio_inputs[2];
            for (const auto* in : {&main, &side, &mono}) // a port marked constant holds one value: here, silence
                for (std::uint32_t c = 0; c < in->channel_count; ++c)
                    if ((in->constant_mask >> c & 1u) != 0 && in->data32[c][i] != 0.0f)
                        return CLAP_PROCESS_ERROR;
            gInfo.sideConstant[0] = side.constant_mask != 0;
            gInfo.sideConstant[1] = mono.constant_mask != 0;
            l[i] = main.data32[0][i] + side.data32[0][i] + mono.data32[0][i];
            if (r != nullptr)
                r[i] = main.data32[1][i] + side.data32[1][i] + mono.data32[0][i];
            continue;
        }
        if (isLive(s))
        {
            // A played note gates the live signal. In an effect the chain plays continuously.
            const auto& in = pr->audio_inputs[0];
            const auto& aux = pr->audio_inputs[1];
            if (aux.constant_mask != (1u << aux.channel_count) - 1 || aux.data32[0][i] != 0.0f)
                return CLAP_PROCESS_ERROR;
            const float gate = s.source == SIXTEEN_INPUT_TRACK ? 1.0f : s.source == SIXTEEN_INPUT_EXTERNAL ? v : 0.0f;
            l[i] = gate * in.data32[0][i];
            if (r != nullptr)
                r[i] = gate * in.data32[in.channel_count - 1][i];
            continue;
        }
        const float g = static_cast<float>(s.gain);
        l[i] = 0.5f * v * g;
        if (r != nullptr)
            r[i] = 0.25f * v * g;
    }
    for (; next < n; ++next)
        applyEvent(p, pr->in_events->get(pr->in_events, next), pr->out_events);
    if (const double g = s.offline ? -1.0 : gInfo.quietGain.exchange(-1.0); g >= 0.0)
        s.gain = g;
    if (sequence)
        s.played += pr->frames_count;
    switch (gInfo.statusMode.load())
    {
        case 1: return CLAP_PROCESS_CONTINUE_IF_NOT_QUIET;
        case 2: return CLAP_PROCESS_TAIL;
        case 3: return CLAP_PROCESS_SLEEP;
        default: return CLAP_PROCESS_CONTINUE;
    }
}

const clap_plugin_t* create(const clap_plugin_factory_t*, const clap_host_t* host, const char* id)
{
    for (int k = 0; k < Kinds; ++k)
        if (std::strcmp(id, kDesc[k].id) == 0)
        {
            auto* s = new Synth {};
            s->host = host;
            s->kind = static_cast<Kind>(k);
            auto* p = new clap_plugin_t {};
            p->desc = &kDesc[k];
            p->plugin_data = s;
            p->init = [](const clap_plugin_t* pl) {
                auto& st = self(pl);
                st.threads = static_cast<const clap_host_thread_check_t*>(
                    st.host->get_extension(st.host, CLAP_EXT_THREAD_CHECK));
                st.timers = static_cast<const clap_host_timer_support_t*>(
                    st.host->get_extension(st.host, CLAP_EXT_TIMER_SUPPORT));
                expectMain(st);
                if (gInfo.refuseInit.load())
                    return false;
                ++gInfo.inits;
                if (st.timers != nullptr)
                    st.timers->register_timer(st.host, 10, &st.timer);
                return true;
            };
            p->destroy = [](const clap_plugin_t* pl) {
                expectMain(self(pl));
                if (self(pl).timers != nullptr && self(pl).timer != CLAP_INVALID_ID)
                    self(pl).timers->unregister_timer(self(pl).host, self(pl).timer);
                delete static_cast<Synth*>(pl->plugin_data);
                delete pl;
            };
            p->activate = [](const clap_plugin_t* pl, double rate, std::uint32_t, std::uint32_t) {
                expectMain(self(pl));
                self(pl).outputChannels = gInfo.outputChannels.load();
                self(pl).rate = rate;
                ++gInfo.activates;
                if (gInfo.refuseActivate)
                    return false;
                self(pl).active = true;
                self(pl).told = false;
                self(pl).transpose = 0;
                if (self(pl).kind == Tracks && ! self(pl).tracksTold)
                    ++gInfo.untoldActivates;
                self(pl).tracksTold = false;
                self(pl).host->request_callback(self(pl).host);
                return true;
            };
            p->deactivate = [](const clap_plugin_t* pl) {
                expectMain(self(pl));
                self(pl).active = false;
                ++gInfo.deactivates;
            };
            p->start_processing = [](const clap_plugin_t* pl) {
                expectAudio(self(pl));
                ++gInfo.starts;
                if (self(pl).offline && gInfo.refuseOfflineStart)
                {
                    ++gInfo.offlineFailures;
                    return false;
                }
                return true;
            };
            p->stop_processing = [](const clap_plugin_t* pl) {
                expectAudio(self(pl));
                ++gInfo.stops;
            };
            p->reset = [](const clap_plugin_t* pl) {
                expectAudio(self(pl));
                self(pl).told = false;
                self(pl).transpose = 0;
                ++gInfo.resets;
            };
            p->process = process;
            p->get_extension = getExtension;
            p->on_main_thread = [](const clap_plugin_t* pl) {
                expectMain(self(pl));
                ++gInfo.mainThreadCallbacks;
            };
            return p;
        }
    return nullptr;
}

const clap_plugin_factory_t kFactory {[](const clap_plugin_factory_t*) -> std::uint32_t { return Kinds; },
                                      [](const clap_plugin_factory_t*, std::uint32_t i) {
                                          return i < Kinds ? &kDesc[i] : nullptr;
                                      },
                                      create};
int gInitCount = 0;

bool presetLoad(const clap_plugin_t* p, std::uint32_t kind, const char* location, const char*)
{
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || location == nullptr)
        return false;
    auto kv = readPreset(location);
    if (kv.count("gain") == 0)
        return false;
    auto& s = *static_cast<Synth*>(p->plugin_data);
    s.gain = std::atof(kv["gain"].c_str());
    if (const auto* h = static_cast<const clap_host_preset_load_t*>(s.host->get_extension(s.host, CLAP_EXT_PRESET_LOAD)))
        h->loaded(s.host, kind, location, nullptr);
    return true;
}

const clap_preset_discovery_provider_descriptor_t kProviderDesc {CLAP_VERSION, "test.presets", "Test presets", "test"};
struct Provider
{
    clap_preset_discovery_provider_t iface {};
    const clap_preset_discovery_indexer_t* indexer = nullptr;
};
const clap_preset_discovery_provider_t* createProvider(const clap_preset_discovery_factory_t*,
                                                       const clap_preset_discovery_indexer_t* indexer, const char*)
{
    auto* pr = new Provider {};
    pr->indexer = indexer;
    pr->iface.desc = &kProviderDesc;
    pr->iface.provider_data = pr;
    pr->iface.init = [](const clap_preset_discovery_provider_t* self) {
        const auto* ix = static_cast<Provider*>(self->provider_data)->indexer;
        const char* dir = std::getenv("FIXTURE_PRESET_DIR");
        if (dir == nullptr)
            return true;
        clap_preset_discovery_filetype_t type {"Test preset", nullptr, "tsyp"};
        ix->declare_filetype(ix, &type);
        clap_preset_discovery_location_t loc {CLAP_PRESET_DISCOVERY_IS_USER_CONTENT, "Test", CLAP_PRESET_DISCOVERY_LOCATION_FILE,
                                              dir};
        return ix->declare_location(ix, &loc);
    };
    pr->iface.destroy = [](const clap_preset_discovery_provider_t* self) {
        delete static_cast<Provider*>(self->provider_data);
    };
    pr->iface.get_metadata = [](const clap_preset_discovery_provider_t*, std::uint32_t kind, const char* location,
                                const clap_preset_discovery_metadata_receiver_t* rx) {
        if (kind != CLAP_PRESET_DISCOVERY_LOCATION_FILE || location == nullptr)
            return false;
        auto kv = readPreset(location);
        if (! rx->begin_preset(rx, kv["name"].c_str(), nullptr))
            return false;
        if (kv.count("plugin") != 0)
        {
            const clap_universal_plugin_id_t uid {"clap", kv["plugin"].c_str()};
            rx->add_plugin_id(rx, &uid);
        }
        rx->add_creator(rx, "fixture");
        return true;
    };
    pr->iface.get_extension = [](const clap_preset_discovery_provider_t*, const char*) -> const void* { return nullptr; };
    return &pr->iface;
}
const clap_preset_discovery_factory_t kPresetFactory {
    [](const clap_preset_discovery_factory_t*) -> std::uint32_t { return 1; },
    [](const clap_preset_discovery_factory_t*, std::uint32_t i) { return i == 0 ? &kProviderDesc : nullptr; },
    createProvider};
} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry {
    CLAP_VERSION,
    [](const char*) {
        ++gInitCount; // the registry inits a binary once while it holds it
        return true;
    },
    [] { --gInitCount; }, // inits not matched by a deinit: a binary that stays mapped (NODELETE) keeps its count
    [](const char* id) -> const void* {
        if (std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0)
            return &kFactory;
        if (std::strcmp(id, CLAP_PRESET_DISCOVERY_FACTORY_ID) == 0)
            return &kPresetFactory;
        if (std::strcmp(id, "org.freesp16.test.init-count") == 0)
            return &gInitCount;
        return nullptr;
    }};
