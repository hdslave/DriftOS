// Dumps DriftOS GENERATE (src/engine/seq/Generative.h) decisions for random settings, one JSON case per line.
// Usage: ref CASES STEPS SALT [panel]. "panel" pins the Quest panel's case: GENERATE on, a 16-step bar, stride 24, SEED 1-16.
#include "engine/seq/Generative.h"
#include <cstdio>
#include <cstdlib>
#include <random>
using namespace engine::seq;
int main(int argc, char** argv)
{
    const int cases = argc > 1 ? std::atoi(argv[1]) : 1000;
    const int steps = argc > 2 ? std::atoi(argv[2]) : 48;
    const unsigned salt = argc > 3 ? std::atoi(argv[3]) : 1;
    const bool panel = argc > 4; // the Quest panel: GENERATE on, one 16-step bar, straight 1/16, SEED 1-16
    std::mt19937_64 rng(0xD21F7 + salt);
    auto R = [&](int a, int b) { return (int)(a + rng() % (unsigned long long)(b - a + 1)); };
    // Favour the ends of each range and the panel's own case (16-step bar, stride 24).
    auto pick = [&](int a, int b) { int r = R(0, 9); return r == 0 ? a : r == 1 ? b : R(a, b); };
    for (int c = 0; c < cases; ++c)
    {
        GenSpec s;
        s.enabled = R(0, 19) != 0;
        s.cell = (std::uint8_t)pick(0, model::kGenCells - 1);
        s.hits = (std::uint8_t)pick(0, 32); s.length = (std::uint8_t)pick(0, 32); s.rotate = (std::uint8_t)pick(0, 31);
        s.part = (std::uint8_t)R(0, 3); s.woggle = (std::uint8_t)pick(0, 100); s.rate = (std::uint8_t)R(0, 5);
        s.smooth = (std::uint8_t)pick(0, 100); s.disturb = (std::uint8_t)pick(0, 100); s.burst = (std::uint8_t)pick(0, 100);
        s.route = (std::uint8_t)R(0, 2); s.seed = (std::uint8_t)pick(0, 16); s.dest = (std::uint8_t)R(0, 7);
        s.input = (std::uint8_t)R(0, 1); s.slide = (std::uint8_t)R(0, 1);
        if (panel) { s.enabled = true; s.seed = (std::uint8_t)R(1, 16); }
        const int span = panel || R(0, 3) ? 16 : pick(1, 64);
        const int stride = panel || R(0, 3) ? 24 : (R(0, 1) ? 16 : 48);
        const long long base = panel || R(0, 3) ? 0 : (long long)R(-200, 400) * 24;
        const unsigned long long seed = rng(), starts = rng() % 100;
        const unsigned long long stored = rng();
        std::printf("{\"s\":{\"enabled\":%s,\"cell\":%d,\"hits\":%d,\"length\":%d,\"rotate\":%d,\"part\":%d,\"woggle\":%d,"
                    "\"rate\":%d,\"smooth\":%d,\"disturb\":%d,\"burst\":%d,\"route\":%d,\"seed\":%d,\"dest\":%d,\"input\":%d,"
                    "\"slide\":%d},\"span\":%d,\"stride\":%d,\"base\":%lld,\"seed\":\"%llu\",\"starts\":\"%llu\",\"stored\":\"%llu\",\"d\":[",
                    s.enabled ? "true" : "false", s.cell, s.hits, s.length, s.rotate, s.part, s.woggle, s.rate, s.smooth,
                    s.disturb, s.burst, s.route, s.seed, s.dest, s.input, s.slide, span, stride, base, seed, starts, stored);
        RandomHalf half;
        const int n = cellSteps(s, span);
        for (int k = 0; k < steps; ++k)
        {
            const int phase = k % std::max(1, span);
            const bool st = (stored >> (phase % 64)) & 1;
            const GenClock clk {base + (long long)k * stride, stride};
            const auto d = decide(s, st, phase, span, clk, seed, starts, &half);
            const auto w = woggleAt(s, n, clk.sixteenth(), seed, starts);
            std::printf("%s[%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d]", k ? "," : "", d.play, d.bare, d.hit, d.velocity,
                        d.ratchet, d.burst, d.offset, d.from, w.stepped, w.woggled, w.hitDelta, w.rotDelta, w.slide,
                        w.velocity, w.burstRatchet, (int)w.clockEdge);
        }
        std::printf("]}\n");
    }
}
