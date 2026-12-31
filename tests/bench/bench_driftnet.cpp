// Sender packing only. A tick holds 48 input frames, split across two
// engine blocks. Compare both transports on the same generated samples.
// bench_driftnet [iterations] [active stereo track mask, e.g. 0x5555]
// 0 iterations runs a short smoke test. All eight bus channels stay active.
#include "app/DriftNet.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv)
{
    using namespace app::driftnet;
    const int ticks = argc > 1 ? std::max(16, std::atoi(argv[1])) : 100000;
    engine::TrackTap::Block a {}, b {};
    if (argc > 2)
    {
        const auto tracks = std::strtoul(argv[2], nullptr, 0);
        for (unsigned t = 0; t < base::kTracks; ++t)
            if ((tracks & (1u << t)) == 0)
                a.present &= ~(std::uint64_t {3} << (2 * t));
        b.present = a.present;
    }
    for (int c = 0; c < kTotal; ++c)
        for (int i = 0; i < base::kBlockFrames; ++i)
        {
            a.samples[c][i] = static_cast<float>(c * 128 + i - 2048) * 0x1p-12f;
            b.samples[c][i] = -a.samples[c][i];
        }
    const Slices input {{{&a, base::kBlockFrames - 16, 16}, {&b, 0, kFrames - 16}}};
    constexpr auto order = sendOrder(true, true);
    for (const bool vban : {false, true})
    {
        unsigned check = 0;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < ticks; ++i)
        {
            if (vban)
            {
                VbanTick packets;
                std::array<base::os::Outgoing, kVbanStreams> batch;
                encodeVban(packets, batch, input, static_cast<unsigned>(i));
                const auto bytes = batch[i % batch.size()].payload;
                check += std::to_integer<unsigned>(bytes[i % bytes.size()]);
            }
            else
            {
                std::array<Packet, kFlows> packets;
                for (unsigned j = 0; j < order.count; ++j)
                {
                    const auto f = order.flow[j];
                    encode(packets[j], input, f, static_cast<std::uint16_t>(i),
                           static_cast<std::uint32_t>(i) * kFrames, 1 ^ kSsrcTag[f], i == 0);
                }
                RepairPacket parity;
                repairPacket(parity, packets, true);
                check += std::to_integer<unsigned>(parity[i % parity.size()]);
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto ns = std::chrono::duration<double, std::nano>(elapsed).count();
        std::printf("%s  %.1f ns/tick  %d ticks  checksum %u\n", vban ? "VBAN" : "DriftNet + repair",
                    ns / ticks, ticks, check);
    }
}
