// A plug-in that plays a sequencer of its own, and the control that hands it the track's notes instead.
//
// Such a plug-in follows the transport by itself, so a note from the track's steps or from GENERATE is lost under its
// own pattern. The control is found by what it says, in plain CLAP, and no plug-in is named here. It is a stepped
// parameter with two values that read either
//   SEQUENCE (or SEQUENCER, PATTERN) and NOTES, or
//   STOP and RUN, in a module that ends in "Sequencer".
#pragma once

#include "plugin/clap/Instance.h"

#include <functional>
#include <span>
#include <string>

namespace plugin::clap
{
struct OwnSequencer
{
    clap_id param = CLAP_INVALID_ID;
    double pattern = 0.0; // it plays its own pattern
    double notes = 0.0;   // it plays the notes it is sent
    bool found() const noexcept { return param != CLAP_INVALID_ID; }
};

using ParamText = std::function<std::string(clap_id, double)>;
OwnSequencer ownSequencer(std::span<const ParamInfo> params, const ParamText& text);
OwnSequencer ownSequencer(const Instance& plugin); // message thread: asks the plug-in for its texts
} // namespace plugin::clap
