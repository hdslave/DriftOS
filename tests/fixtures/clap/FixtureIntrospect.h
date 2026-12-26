// What the behaviour fixture (BehaviourFixture.cpp) saw, read by the tests through a private extension: the fixture
// is loaded into the test process, so the struct is shared memory.
#pragma once

#include <atomic>
#include <cstdint>
#include <initializer_list>

#define FIXTURE_EXT_INTROSPECT "org.freesp16.test.introspect"

struct FixtureIntrospect
{
    // lifecycle calls and how many of them came on the thread CLAP requires (asked through host thread-check)
    std::atomic<int> inits {0}, activates {0}, deactivates {0}, starts {0}, stops {0}, processes {0}, resets {0};
    std::atomic<int> wrongThread {0};
    // events seen by process()
    std::atomic<int> noteOns {0}, noteOffs {0}, chokes {0}, midiNoteOns {0}, midiNoteOffs {0}, midiCcs {0},
        midiBends {0}, expressions {0}, paramValues {0}, gestures {0}, gesturesBeforeLastValue {0};
    std::atomic<int> lastKey {-1}, lastNoteId {-2}, lastChannel {-1}, lastMidiStatus {0};
    std::atomic<int> lastMidiData1 {-1}, lastMidiData2 {-1}; // of the last MIDI message
    std::atomic<int> lastOffKey {-2}, lastOffNoteId {-2}; // the last NOTE_OFF / NOTE_CHOKE
    std::atomic<int> paramMods {0}, cookieMismatches {0};
    std::atomic<double> lastModAmount {0.0};
    std::atomic<std::uint32_t> lastParamTime {0};
    std::atomic<std::uint32_t> lastEventTime {0}, lastFrames {0};
    std::atomic<std::int64_t> lastSteadyTime {-1};
    std::atomic<double> lastTempo {0.0};
    std::atomic<bool> lastPlaying {false};
    std::atomic<int> timerTicks {0}, mainThreadCallbacks {0};
    // clap.render: the last mode set (−1 = never, else CLAP_RENDER_REALTIME / _OFFLINE), the sets off the main thread
    std::atomic<int> renderMode {-1}, renderSetsOffMain {0};
    // knob: process() allocates (heap) on every block; offline / live = in an instance set to offline mode / not.
    std::atomic<bool> allocateInProcess{false};
    std::atomic<int> offlineAllocations{0}, liveAllocations{0};
    // knobs for the tests
    std::atomic<std::uint32_t> latency {0};      // reported by the latency extension
    std::atomic<std::uint32_t> tail {0};         // tail extension (frames)
    std::atomic<int> statusMode {0};             // 0 CONTINUE, 1 CONTINUE_IF_NOT_QUIET, 2 TAIL, 3 SLEEP
    std::atomic<bool> sendNoteEnd {true};        // NOTE_END after the release
    std::atomic<int> releaseFrames {128};        // the sound after a note off
    std::atomic<std::uint32_t> outputChannels {2};
    std::atomic<bool> localSequence {false};     // keep a local sequence running with the host stopped
    std::atomic<float> drone {0.0f};             // a level it sounds at with no note held (× 0.5 L, × 0.25 R, × Gain)
    std::atomic<int> sequenceRestBlocks {0};    // play a pulse after this many silent blocks in PLAY
    std::atomic<bool> refuseActivate {false};    // activate() fails (counted in activates)
    std::atomic<bool> refuseInit {false};        // the plug-in's init() fails (not counted in inits)
    std::atomic<bool> refuseOfflineStart {false}, failOfflineProcess {false};
    std::atomic<int> offlineFailures {0};
    std::atomic<bool> stampState {false};        // state save appends a count of saves: other bytes every time
    std::atomic<double> selfGain {-1.0};         // >= 0: a live instance's next process() sets and reports Gain
    std::atomic<double> quietGain {-1.0};        // >= 0: it sets Gain after its events and says nothing of it
    // test.synth.sequencer: its count (0 from PLAY, 1 from the song position), a new Seed at every bar line it plays
    // past (reported as derived, CLAP_EVENT_DONT_RECORD, or as an edit), the seeds live instances reported, and (>= 0)
    // a Seed a live instance's next process() takes and reports as derived, playing or not
    std::atomic<int> sequenceCount {0};
    std::atomic<bool> seedEveryBar {false}, seedDerived {true};
    std::atomic<int> liveSeeds {0};
    std::atomic<double> derivedSeed {-1.0};
    // where a live instance's own sequence last started (PLAY, as it sees it): the song position (beats) and the frames
    // of that process call (−1 / 0: not yet)
    std::atomic<double> sequenceStart {-1.0};
    std::atomic<std::uint32_t> sequenceStartFrames {0};
    // test.synth.transpose: the value and number of set_transpose calls, the process() calls that came before the first
    // of them after an activate() or reset(), the last note on's key with the value added (every synth: its own, 0
    // without one), and the struct it offers: 0 good, 1 another version, 2 too short, 3 no callback
    std::atomic<int> transpose {0}, transposeCalls {0}, untoldBlocks {0}, lastPitch {-1}, transposeFault {0};
    // test.tracks: the last set_tracks and how many came, those that came while it was active, the activate() calls no
    // set_tracks came before (each since the last one), the wanted() calls and those for the main port, the track it
    // wants on each of its other inputs (ports 1 and 2), whether they were marked constant in the last process(), and
    // the struct it offers: 0 good, 1 another version, 2 too short, 3 no set_tracks, 4 no wanted
    std::atomic<int> trackCount {-1}, trackOwn {-1}, trackCalls {0}, trackCallsActive {0}, untoldActivates {0};
    std::atomic<int> wantedCalls {0}, wantedMain {0}, tracksFault {0};
    std::atomic<std::uint32_t> wantTrack[2] {0, 0};
    std::atomic<bool> sideConstant[2] {false, false};

    void reset() noexcept
    {
        for (auto* a : {&inits, &activates, &deactivates, &starts, &stops, &processes, &resets, &wrongThread, &noteOns,
                        &noteOffs, &chokes, &midiNoteOns, &midiNoteOffs, &midiCcs, &midiBends, &expressions,
                        &paramValues, &gestures, &gesturesBeforeLastValue, &timerTicks, &mainThreadCallbacks, &statusMode})
            a->store(0);
        lastKey = -1;
        lastNoteId = -2;
        lastOffKey = lastOffNoteId = -2;
        paramMods = 0;
        cookieMismatches = 0;
        lastModAmount = 0.0;
        lastParamTime = 0;
        lastChannel = -1;
        lastMidiStatus = 0;
        lastMidiData1 = lastMidiData2 = -1;
        lastEventTime = 0;
        lastFrames = 0;
        lastSteadyTime = -1;
        lastTempo = 0.0;
        lastPlaying = false;
        renderMode = -1;
        renderSetsOffMain = 0;
        allocateInProcess = false;
        offlineAllocations = liveAllocations = 0;
        latency = 0;
        tail = 0;
        sendNoteEnd = true;
        releaseFrames = 128;
        outputChannels = 2;
        localSequence = false;
        drone = 0.0f;
        sequenceRestBlocks = 0;
        refuseActivate = false;
        refuseInit = false;
        refuseOfflineStart = false;
        failOfflineProcess = false;
        offlineFailures = 0;
        stampState = false;
        selfGain = -1.0;
        quietGain = -1.0;
        sequenceCount = 0;
        seedEveryBar = false;
        seedDerived = true;
        liveSeeds = 0;
        derivedSeed = -1.0;
        sequenceStart = -1.0;
        sequenceStartFrames = 0;
        transpose = transposeCalls = untoldBlocks = transposeFault = 0;
        lastPitch = -1;
        trackCount = trackOwn = -1;
        trackCalls = trackCallsActive = untoldActivates = wantedCalls = wantedMain = tracksFault = 0;
        for (int k = 0; k < 2; ++k)
        {
            wantTrack[k] = 0;
            sideConstant[k] = false;
        }
    }
};
