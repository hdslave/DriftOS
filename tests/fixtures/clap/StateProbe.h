// What the state fixture (StateFixture.cpp) saw its host do, for the tests of how often and how a plug-in's state is
// saved. A test opens the fixture library itself (base::os::DynLib) and reads the counts through the exported
// clap_state_probe(). The counts only grow.
#pragma once

#include <atomic>
#include <cstdint>

#ifndef STATE_FIXTURE_BYTES // a build for an SP-16 gives it, where no test sets stateBytes
#define STATE_FIXTURE_BYTES 64
#endif

struct ClapStateProbe
{
    std::atomic<std::uint32_t> stateBytes = STATE_FIXTURE_BYTES; // set by a test: how large a state is (at least 8)
    std::atomic<int> saves = 0;                 // clap.state save calls
    std::atomic<bool> failSaves = false;        // set by a test: a save reports that it did not work
};

using ClapStateProbeFn = ClapStateProbe* (*) ();
