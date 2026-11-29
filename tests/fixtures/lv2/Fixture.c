#include <lv2/atom/util.h>
#include <lv2/core/lv2.h>
#include <lv2/midi/midi.h>
#include <lv2/state/state.h>
#include <lv2/urid/urid.h>
#include <lv2/worker/worker.h>

#include <stdbool.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    void* port[5];
    const LV2_Worker_Schedule* schedule;
    LV2_URID midi, key, integer;
    bool synth, on, scheduled;
    atomic_int boost;
} Fixture;

static LV2_Handle instantiate(const LV2_Descriptor* d, double rate, const char* dir,
                              const LV2_Feature* const* features)
{
    (void) rate;
    (void) dir;
    Fixture* f = calloc(1, sizeof(*f));
    if (! f)
        return NULL;
    f->synth = strcmp(d->URI, "urn:hdslave:test:synth") == 0;
    atomic_init(&f->boost, 1);
    for (const LV2_Feature* const* it = features; *it; ++it)
    {
        if (strcmp((*it)->URI, LV2_URID__map) == 0)
        {
            const LV2_URID_Map* map = (*it)->data;
            f->midi = map->map(map->handle, LV2_MIDI__MidiEvent);
            f->key = map->map(map->handle, "urn:hdslave:test:boost");
            f->integer = map->map(map->handle, LV2_ATOM__Int);
        }
        if (strcmp((*it)->URI, LV2_WORKER__schedule) == 0)
            f->schedule = (*it)->data;
    }
    return f;
}

static void connect(LV2_Handle handle, uint32_t port, void* data)
{
    Fixture* f = handle;
    f->port[port] = data;
}

static void run(LV2_Handle handle, uint32_t frames)
{
    Fixture* f = handle;
    if (! f->synth)
    {
        const float gain = *(const float*) f->port[4];
        if (gain > 0.75f && ! f->scheduled && f->schedule)
        {
            const int boost = 2;
            f->scheduled = f->schedule->schedule_work(f->schedule->handle, sizeof(boost), &boost) == LV2_WORKER_SUCCESS;
        }
        const float scale = gain * (float) atomic_load(&f->boost);
        for (uint32_t i = 0; i < frames; ++i)
        {
            ((float*) f->port[2])[i] = ((const float*) f->port[0])[i] * scale;
            ((float*) f->port[3])[i] = ((const float*) f->port[1])[i] * scale;
        }
        return;
    }
    const LV2_Atom_Sequence* sequence = f->port[0];
    const LV2_Atom_Event* e = lv2_atom_sequence_begin(&sequence->body);
    for (uint32_t i = 0; i < frames; ++i)
    {
        while (! lv2_atom_sequence_is_end(&sequence->body, sequence->atom.size, e) && e->time.frames <= i)
        {
            if (e->body.type == f->midi && e->body.size >= 3)
            {
                const uint8_t* msg = LV2_ATOM_BODY_CONST(&e->body);
                const unsigned code = msg[0] & 0xf0u;
                if (code == 0x80u || code == 0x90u)
                    f->on = code == 0x90u && msg[2] != 0;
            }
            e = lv2_atom_sequence_next(e);
        }
        ((float*) f->port[1])[i] = f->on ? *(const float*) f->port[2] : 0.0f;
    }
}

static LV2_Worker_Status work(LV2_Handle handle, LV2_Worker_Respond_Function respond, LV2_Worker_Respond_Handle out,
                              uint32_t size, const void* data)
{
    (void) handle;
    return respond(out, size, data);
}

static LV2_Worker_Status response(LV2_Handle handle, uint32_t size, const void* data)
{
    if (size != sizeof(int))
        return LV2_WORKER_ERR_UNKNOWN;
    int boost;
    memcpy(&boost, data, size);
    atomic_store(&((Fixture*) handle)->boost, boost);
    return LV2_WORKER_SUCCESS;
}

static LV2_State_Status save(LV2_Handle handle, LV2_State_Store_Function store, LV2_State_Handle state, uint32_t flags,
                            const LV2_Feature* const* features)
{
    (void) features;
    Fixture* f = handle;
    const int boost = atomic_load(&f->boost);
    return store(state, f->key, &boost, sizeof(boost), f->integer, flags);
}

static LV2_State_Status restore(LV2_Handle handle, LV2_State_Retrieve_Function retrieve, LV2_State_Handle state,
                               uint32_t flags, const LV2_Feature* const* features)
{
    (void) flags;
    (void) features;
    Fixture* f = handle;
    size_t size = 0;
    const void* data = retrieve(state, f->key, &size, NULL, NULL);
    if (data)
        return response(handle, (uint32_t) size, data) == LV2_WORKER_SUCCESS ? LV2_STATE_SUCCESS : LV2_STATE_ERR_BAD_TYPE;
    return LV2_STATE_SUCCESS;
}

static void cleanup(LV2_Handle instance) { free(instance); }

static const void* extension(const char* uri)
{
    static const LV2_Worker_Interface w = {work, response, NULL};
    static const LV2_State_Interface s = {save, restore};
    if (strcmp(uri, LV2_WORKER__interface) == 0)
        return &w;
    if (strcmp(uri, LV2_STATE__interface) == 0)
        return &s;
    return NULL;
}

LV2_SYMBOL_EXPORT const LV2_Descriptor* lv2_descriptor(uint32_t index)
{
    static const LV2_Descriptor desc[] = {
        {"urn:hdslave:test:gain", instantiate, connect, NULL, run, NULL, cleanup, extension},
        {"urn:hdslave:test:synth", instantiate, connect, NULL, run, NULL, cleanup, NULL}
    };
    return index < sizeof(desc) / sizeof(desc[0]) ? &desc[index] : NULL;
}
