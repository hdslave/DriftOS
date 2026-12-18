// Touch Arp and USER2 XY FX: XY FX keeps the strip in USER2 (README: XFADER and XY FX keep priority), so USER2's
// arp never arms there and a held key on the selected track still sounds.
#include "MidiRig.h"

#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "model/TouchArp.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <vector>

using miditest::Rig;

namespace
{
struct Fx2
{
    Rig r;
    std::unique_ptr<model::Project> p = model::newProject();
    std::vector<const engine::seq::PatternData*> patterns;
    Fx2()
    {
        p->scenes[0].tracks[0].type = model::TrackType::Midi;
        p->scenes[0].tracks[0].midi.length = 1.0;
    }
    ~Fx2()
    {
        for (int q = 0; q < base::kPatterns; ++q)
            r.e->sequencer().install(0, q, nullptr);
        for (const auto* d : patterns)
            engine::seq::destroyPattern(d);
    }
    void install()
    {
        r.e->installScene(*engine::scene::buildSceneImage(*p, 0, r.e->fx()));
        for (int q = 0; q < base::kPatterns; ++q)
        {
            const auto* d = engine::seq::buildPattern(p->scenes[0].patterns[static_cast<std::size_t>(q)]);
            patterns.push_back(d);
            r.e->sequencer().install(0, q, d);
        }
    }
    std::vector<miditest::Sent> ons() const
    {
        std::vector<miditest::Sent> v;
        for (const auto& s : r.sent(0x90, 0))
            if (s.bytes[2] > 0)
                v.push_back(s);
        return v;
    }
};
} // namespace

// USER2 XY FX routes every strip message to XY FX in USER2 (EngineBridge), so the ribbon is never touched there and
// Touch Arp cannot play. beginTouchArp must not arm USER2's arp, or NOTES › HELD KEYS would capture (silence) the
// selected track's keys.
TEST_CASE("Touch Arp: USER2 XY FX keeps the strip, so a held key still plays on HELD KEYS", "[ribbon]")
{
    Fx2 f;
    f.install();
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    bank.arp[model::touch::Source] = 1; // HELD KEYS
    auto& ribbon = f.r.e->ribbon();
    ribbon.setUser2Xy(true);
    ribbon.setBank(1, bank);
    ribbon.setMode(model::ribbon::Mode::User2);
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 64, 110});
    f.r.blocks(2);
    CHECK_FALSE(f.r.e->touchArp().enabled()); // the strip belongs to XY FX: nothing can play the arp
    CHECK(f.ons().size() == 1);               // so the key should sound as usual
}

// The rig plays a MIDI IN key on the track when the bank's arp is off.
TEST_CASE("Touch Arp: USER2 XY FX on, Touch Arp off: a held key plays", "[ribbon]")
{
    Fx2 f;
    f.install();
    engine::mod::RibbonBank bank;
    bank.arp = model::touch::preset(0);
    bank.arp[model::touch::Enabled] = 0;
    bank.arp[model::touch::Source] = 1;
    auto& ribbon = f.r.e->ribbon();
    ribbon.setUser2Xy(true);
    ribbon.setBank(1, bank);
    ribbon.setMode(model::ribbon::Mode::User2);
    f.r.blocks(1);
    f.r.in(f.r.frame() + 1, {0x90, 64, 110});
    f.r.blocks(2);
    CHECK(f.ons().size() == 1);
}
