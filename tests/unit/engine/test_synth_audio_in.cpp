// External Synth AUDIO IN (track.synthInput): an External Synth track plays the unit's INPUT 1-2 through its own
// strip, as a THRU track does: OFF by default, IN 1-2 stereo, IN 1 or IN 2 on both sides, 2 ms fades on every change,
// the scene's setting installed on a scene change and carried by a track exchange.
#include "NoteRig.h"

#include "model/InputCodes.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using namespace notetest;

namespace
{
constexpr float kAs1 = 3.0f; // TrackField::Type: External Synth (TORAIZ AS-1 / synth preset)

struct Input
{
    alignas(16) float l[kBlockFrames];
    alignas(16) float r[kBlockFrames];
    Input()
    {
        for (int i = 0; i < kBlockFrames; ++i)
        {
            l[i] = 0.3f * std::sin(0.1f * static_cast<float>(i)) + 0.05f;
            r[i] = -0.2f - 0.001f * static_cast<float>(i);
        }
    }
};

// Blocks until a 2 ms fade (88 frames) has run out.
void settle(Rig& r, const Input& in)
{
    for (int i = 0; i < 3; ++i)
        r.block(in.l, in.r);
}

bool exact(const Rig& r, int t, const float* wantL, const float* wantR)
{
    const auto& o = r.out[static_cast<std::size_t>(t)];
    for (int i = 0; i < kBlockFrames; ++i)
        if (o.l[i] != wantL[i] || o.r[i] != wantR[i])
            return false;
    return true;
}
} // namespace

TEST_CASE("synth audio in: the modes map to LINE IN codes; anything else is OFF", "[notes][synthInput]")
{
    using namespace model::input;
    CHECK(synthInputCode(kSynthInputOff) == -1);
    CHECK(synthInputCode(kSynthInputStereo) == kCodeLine);
    CHECK(synthInputCode(kSynthInputIn1) == kCodeLineL);
    CHECK(synthInputCode(kSynthInputIn2) == kCodeLineR);
    CHECK(synthInputCode(4) == -1);
    CHECK(synthInputCode(-1) == -1);
    CHECK(trackFieldOf(params::ParamId::TrackSynthInput) == TrackField::SynthInput);
}

TEST_CASE("synth audio in: OFF (the default) keeps an External Synth track silent", "[notes][synthInput]")
{
    const Input in;
    auto r = makeRig();
    r->param(5, TrackField::Type, kAs1);
    settle(*r, in);
    CHECK((r->active & (1u << 5)) == 0);
    CHECK(r->router.settings(0, 5).synthInput == 0);
}

TEST_CASE("synth audio in: IN 1-2 passes LINE IN through bit-exactly; IN 1 / IN 2 play one side on both",
          "[notes][synthInput]")
{
    const Input in;
    auto r = makeRig();
    r->param(5, TrackField::Type, kAs1);
    r->param(5, TrackField::SynthInput, 1.0f); // IN 1-2
    r->block(in.l, in.r);
    CHECK(std::fabs(r->out[5].l[0]) < std::fabs(in.l[0])); // fades in over 2 ms
    settle(*r, in);
    REQUIRE((r->active & (1u << 5)) != 0);
    CHECK(exact(*r, 5, in.l, in.r));
    CHECK(r->bank().finished(5)); // no envelope

    r->param(5, TrackField::SynthInput, 2.0f); // IN 1: INPUT 1 on both sides
    r->block(in.l, in.r);
    CHECK(r->out[5].r[0] == in.r[0]); // the old input on the crossfade's first frame
    settle(*r, in);
    CHECK(exact(*r, 5, in.l, in.l));

    r->param(5, TrackField::SynthInput, 3.0f); // IN 2: INPUT 2 on both sides
    settle(*r, in);
    CHECK(exact(*r, 5, in.r, in.r));

    // Notes to the synth do not gate the input.
    r->router.push(Rig::event(5, NoteKind::On, 0));
    r->block(in.l, in.r);
    CHECK(exact(*r, 5, in.r, in.r));

    r->param(5, TrackField::SynthInput, 0.0f); // OFF: fades out, then silent
    r->block(in.l, in.r);
    CHECK(std::fabs(r->out[5].l[63]) < std::fabs(in.r[63]));
    settle(*r, in);
    CHECK((r->active & (1u << 5)) == 0);
}

TEST_CASE("synth audio in: only an External Synth track plays it; type changes fade", "[notes][synthInput]")
{
    const Input in;
    auto r = makeRig();
    r->param(3, TrackField::SynthInput, 1.0f); // set while SAMPLE: no audio
    settle(*r, in);
    CHECK((r->active & (1u << 3)) == 0);
    r->param(3, TrackField::Type, 2.0f); // MIDI: no audio either
    settle(*r, in);
    CHECK((r->active & (1u << 3)) == 0);
    r->param(3, TrackField::Type, kAs1); // External Synth: the input plays
    settle(*r, in);
    CHECK(exact(*r, 3, in.l, in.r));
    r->param(3, TrackField::Type, 0.0f); // back to SAMPLE: fades out
    r->block(in.l, in.r);
    CHECK(std::fabs(r->out[3].l[63]) < std::fabs(in.l[63]) + 1e-6f);
    settle(*r, in);
    CHECK((r->active & (1u << 3)) == 0);
}

TEST_CASE("synth audio in: a THRU track keeps its own SOURCE; two tracks on one input both play it",
          "[notes][synthInput]")
{
    const Input in;
    auto r = makeRig();
    r->param(1, TrackField::Type, 1.0f); // THRU on LINE IN R
    r->param(1, TrackField::Input, static_cast<float>(model::input::kCodeLineR));
    r->param(1, TrackField::SynthInput, 1.0f); // ignored on a THRU track
    r->param(2, TrackField::Type, kAs1);
    r->param(2, TrackField::SynthInput, 2.0f); // IN 1
    r->param(4, TrackField::Type, kAs1);
    r->param(4, TrackField::SynthInput, 2.0f); // IN 1 as well
    settle(*r, in);
    CHECK(exact(*r, 1, in.r, in.r));
    CHECK(exact(*r, 2, in.l, in.l));
    CHECK(exact(*r, 4, in.l, in.l));
    // THRU back from External Synth: its SOURCE is the one it had.
    r->param(1, TrackField::Type, kAs1);
    settle(*r, in);
    CHECK(exact(*r, 1, in.l, in.r)); // AUDIO IN IN 1-2
    r->param(1, TrackField::Type, 1.0f);
    settle(*r, in);
    CHECK(exact(*r, 1, in.r, in.r));
}

TEST_CASE("synth audio in: each scene keeps its setting; a track exchange carries it", "[notes][synthInput]")
{
    const Input in;
    auto r = makeRig();
    for (int scene = 0; scene < 2; ++scene)
        r->param(6, TrackField::Type, kAs1, scene);
    r->param(6, TrackField::SynthInput, 1.0f, 0);
    r->param(6, TrackField::SynthInput, 3.0f, 1); // another scene: stored, not heard yet
    settle(*r, in);
    CHECK(exact(*r, 6, in.l, in.r));
    r->router.setScene(1);
    settle(*r, in);
    CHECK(exact(*r, 6, in.r, in.r));
    r->router.setScene(0);
    settle(*r, in);
    CHECK(exact(*r, 6, in.l, in.r));

    r->router.exchangeTracks(0, 6, 9, true);
    r->sources.exchangeTracks(6, 9);
    settle(*r, in);
    CHECK((r->active & (1u << 6)) == 0);
    CHECK(exact(*r, 9, in.l, in.r));
}
