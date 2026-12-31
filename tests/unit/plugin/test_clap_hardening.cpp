// Unit tests for CLAP host hardening: lock-free param cookie delivery, wrong-thread callback blocking,
// non-finite guards, MIDI velocity clamping, gesture headroom/pairing, output overflow accounting,
// extension re-query across restarts, and PluginEffect::process frame clamping.
#include "PluginTestUtil.h"
#include "plugin/adapters/PluginEffect.h"
#include "plugin/clap/Events.h"
#include "plugin/clap/PluginScreen.h"
#include "plugin/clap/RemoteControls.h"

#include <clap/ext/params.h>
#include <clap/ext/state.h>

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>

using plugin::clap::DsoRegistry;
using plugin::clap::InputEvents;
using plugin::clap::Instance;
using plugin::clap::NoteDialect;
using plugin::clap::OutputEvents;
using plugin::clap::PluginScreen;
using plugin::clap::RemoteControls;
using plugin::clap::Role;
using NK = engine::notes::NoteKind;

namespace
{
constexpr clap_id kGain = 1;
constexpr clap_id kRestart = 2;

void* expectedCookie(clap_id id) noexcept
{
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xC0010000u + id));
}
} // namespace

TEST_CASE("CLAP Events clamp velocities, reject non-finite values, and count output overflows",
          "[plugin][clap][hardening]")
{
    InputEvents in;

    // MIDI NoteOff velocity is clamped to [0..127].
    engine::notes::NoteEvent off {};
    off.kind = NK::Off;
    off.key = 60;
    off.semitones = 0;
    off.velocity = 255;
    REQUIRE(plugin::clap::pushNote(in, NoteDialect::Midi, 0, off, 64));
    const auto* mh = in.at(0);
    REQUIRE(mh != nullptr);
    REQUIRE(mh->type == CLAP_EVENT_MIDI);
    const auto* me = reinterpret_cast<const clap_event_midi_t*>(mh);
    CHECK(me->data[2] == 127);

    // CLAP NoteOn/NoteOff velocity is clamped to [0.0..1.0].
    engine::notes::NoteEvent on {};
    on.kind = NK::On;
    on.semitones = 0;
    on.velocity = 255;
    REQUIRE(plugin::clap::pushNote(in, NoteDialect::Clap, 0, on, 64));
    const auto* noteHeader = in.at(1);
    REQUIRE(noteHeader != nullptr);
    REQUIRE(noteHeader->type == CLAP_EVENT_NOTE_ON);
    clap_event_note_t note {};
    REQUIRE(noteHeader->size == sizeof note);
    std::memcpy(&note, noteHeader, sizeof note);
    CHECK(note.velocity == Catch::Approx(1.0));

    // A plug-in can tell what is played by hand from what the steps play.
    using engine::notes::NoteSource;
    for (const auto source : {NoteSource::Pad, NoteSource::Midi, NoteSource::Sequencer, NoteSource::Retrigger,
                              NoteSource::Repeat, NoteSource::Preview})
        for (const auto kind : {NK::On, NK::Off})
        {
            InputEvents one;
            auto e = on;
            e.kind = kind;
            e.source = source;
            REQUIRE(plugin::clap::pushNote(one, NoteDialect::Clap, 0, e, 64));
            const bool steps = source == NoteSource::Sequencer || source == NoteSource::Retrigger;
            CHECK(one.at(0)->flags == (steps ? 0u : static_cast<std::uint32_t>(CLAP_EVENT_IS_LIVE)));
        }

    // Non-finite Bend, Pressure, and Cc are rejected before std::lround.
    for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                      -std::numeric_limits<float>::infinity()})
    {
        engine::notes::NoteEvent b {};
        b.kind = NK::Bend;
        b.value = bad;
        CHECK_FALSE(plugin::clap::pushNote(in, NoteDialect::Midi, 0, b, 64));
        CHECK_FALSE(plugin::clap::pushNote(in, NoteDialect::Clap, 0, b, 64));

        engine::notes::NoteEvent p {};
        p.kind = NK::Pressure;
        p.value = bad;
        CHECK_FALSE(plugin::clap::pushNote(in, NoteDialect::Midi, 0, p, 64));
        CHECK_FALSE(plugin::clap::pushNote(in, NoteDialect::Clap, 0, p, 64));

        engine::notes::NoteEvent cc {};
        cc.kind = NK::Cc;
        cc.key = 74;
        cc.value = bad;
        CHECK_FALSE(plugin::clap::pushNote(in, NoteDialect::Midi, 0, cc, 64));
    }

    // OutputEvents counts dropped events once kCapacity is exceeded.
    OutputEvents out;
    clap_event_param_value_t pv {};
    pv.header = {sizeof pv, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
    pv.param_id = kGain;
    pv.value = 0.5;
    for (std::uint32_t i = 0; i < OutputEvents::kCapacity; ++i)
        REQUIRE(out.list()->try_push(out.list(), &pv.header));
    CHECK(out.dropped() == 0);
    CHECK_FALSE(out.list()->try_push(out.list(), &pv.header));
    CHECK(out.dropped() == 1);
}

TEST_CASE("CLAP Instance forwards param cookies lock-free in process(), automate(), and modulate()",
          "[plugin][clap][hardening]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto* info = static_cast<FixtureIntrospect*>(const_cast<void*>(h.inst->extension(FIXTURE_EXT_INTROSPECT)));
    REQUIRE(info != nullptr);
    info->reset();

    Instance::RtParamView view {};
    REQUIRE(h.inst->rtParam(kGain, view));
    CHECK(view.id == kGain);
    CHECK(view.cookie == expectedCookie(kGain));
    CHECK_FALSE(h.inst->rtParam(9999, view));

    // Host edit queued via setValue() delivers exact cookie on process().
    REQUIRE(h.inst->setValue(kGain, 0.75));
    plugintest::Block b;
    REQUIRE(h.block({}, b));

    // automate() and modulate() also deliver exact cookies.
    h.audio.run([&] {
        CHECK(h.inst->automate(kGain, 0.5, 4));
        CHECK(h.inst->modulate(kGain, 0.1, 8));
        h.inst->process(h.ctx, nullptr, nullptr, b.l.data(), b.r.data());
    });
    CHECK(info->paramValues.load() >= 2);
    CHECK(info->paramMods.load() >= 1);
    CHECK(info->cookieMismatches.load() == 0);
}

TEST_CASE("CLAP Instance rejects non-finite edits and blocks wrong-thread host callbacks",
          "[plugin][clap][hardening]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    const double initial = h.inst->value(kGain);
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                       -std::numeric_limits<double>::infinity()})
    {
        CHECK_FALSE(h.inst->edit(kGain, bad));
        CHECK_FALSE(h.inst->setValue(kGain, bad));
    }
    CHECK(h.inst->value(kGain) == Catch::Approx(initial));

    // Calling main-thread host callbacks from the audio thread logs a violation and MUST NOT execute them.
    const auto* host = h.inst->host();
    const auto* stateHost = static_cast<const clap_host_state_t*>(host->get_extension(host, CLAP_EXT_STATE));
    const auto* paramsHost = static_cast<const clap_host_params_t*>(host->get_extension(host, CLAP_EXT_PARAMS));
    REQUIRE(stateHost != nullptr);
    REQUIRE(paramsHost != nullptr);

    h.inst->clearDirty();
    const auto before = h.inst->pluginThreadViolations();
    h.audio.run([&] {
        stateHost->mark_dirty(host);
        paramsHost->rescan(host, CLAP_PARAM_RESCAN_VALUES);
    });
    CHECK(h.inst->pluginThreadViolations() == before + 2);
    CHECK_FALSE(h.inst->stateDirty());
}

TEST_CASE("CLAP Instance balances gestures under queue pressure and RemoteControls/PluginScreen survive restart",
          "[plugin][clap][hardening]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    // Fill toAudio_ until fewer than 3 slots remain; setValue() must refuse without pushing an unmatched BEGIN.
    int pushed = 0;
    while (h.inst->hasEditRoom(3) && pushed < 600)
    {
        REQUIRE(h.inst->edit(kGain, 0.25 + 0.001 * (pushed % 100)));
        ++pushed;
    }
    CHECK_FALSE(h.inst->hasEditRoom(3));
    CHECK_FALSE(h.inst->setValue(kGain, 0.9));

    // Fill the remaining slot so fewer than 2 remain; RemoteControls::turn() must refuse without an unmatched BEGIN.
    while (h.inst->hasEditRoom(2) && pushed < 600)
    {
        REQUIRE(h.inst->edit(kGain, 0.25 + 0.001 * (pushed % 100)));
        ++pushed;
    }
    CHECK_FALSE(h.inst->hasEditRoom(2));
    RemoteControls rc(*h.inst);
    CHECK_FALSE(rc.turn(0, false, 1, 100)); // queue full: must not leave an open unmatched gesture

    // Drain the queue via process(), trigger a restart, and verify RemoteControls & PluginScreen stay healthy.
    plugintest::Block b;
    for (int i = 0; i < 6 && h.inst->editsPending(); ++i)
        h.block({}, b);
    CHECK_FALSE(h.inst->editsPending());

    PluginScreen scr(*h.inst);
    const auto r0 = h.inst->restarts();
    REQUIRE(h.inst->setValue(kRestart, 1.0));
    h.block({}, b);
    for (int i = 0; i < 4 && h.inst->restarts() == r0; ++i)
    {
        h.inst->idle(static_cast<std::uint32_t>(200 + i * 16));
        h.block({}, b);
    }
    CHECK(h.inst->restarts() > r0);
    REQUIRE(rc.reset(0, true, true));
    h.block({}, b);
    CHECK(h.inst->value(kGain) == Catch::Approx(1.0));
    rc.idle(300);
    (void) scr.frame(300);
    CHECK(rc.pageCount() > 0);
}

TEST_CASE("PluginEffect::process clamps zero and negative frame counts", "[plugin][clap][hardening]")
{
    DsoRegistry reg;
    auto created = Instance::create(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
    REQUIRE(created);
    auto inst = std::move(created.value());
    REQUIRE(inst->activate(44100.0));
    auto* fx = new plugin::adapters::PluginEffect(std::move(inst));

    std::array<float, engine::kBlockFrames> l {}, r {};
    l.fill(0.25f);
    r.fill(-0.25f);

    engine::BlockContext ctx {};
    ctx.frames = 0;
    fx->process(ctx, l.data(), r.data());
    CHECK(l[0] == 0.25f);
    CHECK(r[0] == -0.25f);

    ctx.frames = -8;
    fx->process(ctx, l.data(), r.data());
    CHECK(l[0] == 0.25f);
    CHECK(r[0] == -0.25f);
    fx->release();
}
