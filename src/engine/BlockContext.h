// What every engine step knows about the block it renders (plan §5.2 step 3): the transport's PPQ span, the
// effective tempo and the play edges, and the transport commands the bridge drain hands to the transport.
#pragma once

#include "engine/Block.h"

#include <cstdint>

namespace engine
{
// A transport command (applied by the bridge drain at the next block start; engine/transport/Transport.h lists the
// meanings). value: Play = pre-count bars (0–2), Stop = 0 pause / 1 stop / 2 hard stop, Pause = 1 the PLAY key's
// (loops fade) / 0 a plain pause, HardStop = 1 GATE PLAY's release (a held XY effect stays on) / 0 the second STOP,
// SetTempo = BPM, Locate = PPQ.
struct TransportCmd
{
    enum Kind : std::uint8_t
    {
        Play,
        Stop,
        Pause,
        HardStop,
        Continue,
        SetTempo,
        Locate
    } kind;
    double value;
    int pluginDeck = -1; // unshifted panel transport on a plug-in strip, otherwise global
};

struct BlockContext
{
    double sampleRate = base::kEngineRate;
    // kBlockFrames, but for a PLUGIN track's instrument as UNFREEZE hands over to it (SourceBank::handOver): its block
    // in two calls, one of `offset` frames, then the rest from `offset` on.
    int frames = kBlockFrames;
    int offset = 0;                          // where in the engine's block this call starts
    double ppqStart = 0.0, ppqEnd = 0.0;     // [p0, p1) of this block; equal while stopped or paused
    double bpm = 120.0;                      // the effective tempo (nudge and sync applied)
    double beats = 0.0; // quarters that never stand still: ppqStart, and on at that tempo once it stops (DECK's SYNC)
    double barBpm = 0.0; // the tempo a bar lasts at (Transport::barBpm: a followed clock's without its phase
                         // steer, else the stored tempo; no nudge), what a take of bars is sized at; 0 = bpm
    bool playing = false, startedThisBlock = false, stoppedThisBlock = false;
    bool releaseInstrumentsThisBlock = false; // First STOP, including when already paused.
    bool hardStopThisBlock = false;    // the second STOP or GATE PLAY's release (Transport)
    bool continuedThisBlock = false; // the start edge is a Continue's (a pause resumed, a MIDI Continue): the song
                                     // position goes on, not Play's new run from step 1
    std::uint64_t blockIndex = 0;            // blocks rendered before this one
    std::int64_t timeNs = 0; // when the device came for it, monotonic, its place in the period added (0: no device clock)
    bool locatedThisBlock = false;           // explicit locate or a hard external-clock phase correction

    int startFrame = 0; // first playing frame of a start block (pre-count, MIDI Start / Continue)
    double startPpq = 0.0; // transport position at that edge, before rounding to a frame

    bool internalDeckClock = false; // a quantized PLAY may join the internal bar
    bool deckOnly = false; // songs carry the internal clock after an explicit sequencer stop
    int deckStartBars = base::kStockBarsPerPattern; // SYNC START at PLAY, zero for BEAT
    bool deckClockArmed = false; // a ready synced deck can start the internal sequencer at its own position

    bool pluginClockArmed = false; // a free song with a grid can start the selected plug-in sequences

    double deckBeat() const noexcept { return playing ? ppqStart : beats; }
    double barTempo() const noexcept { return barBpm > 0.0 ? barBpm : bpm; }
};
} // namespace engine
