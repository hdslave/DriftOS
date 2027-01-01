// What the SCENE MANAGER shows of the project that is not a parameter value (v1 read the model directly): per scene
// its name and content, per pattern its length, content and trigger steps (the SEQ. overview, the TRACK tab's
// content marks), the switch the engine has queued and the step it plays. The domain keeps it current; the
// "sceneManager" view. Null or a short `scenes`: empty default scenes (16-step patterns, no content). Scene colour and
// scene BPM are the scene.colour / scene.bpm parameters (scene scope).
#pragma once

#include "base/StepMask.h"

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>

namespace gui::screens
{
// FOLLOW ACTIONS (ported from tristantinus's SP-16 APP): a rule as the screen shows it. action 0 OFF, 1 NEXT, 2 PREV,
// 3 FIRST, 4 LAST, 5 RANDOM, 6 OTHER, 7 GOTO, 8 STOP; count 1–64 (plays, or bars when `bars`); chance 1–100 %; target
// 0–15 (GOTO).
struct FollowRuleView
{
    std::uint8_t action = 0, count = 1, chance = 100, target = 0;
    bool bars = false;
};
struct ScenePattern
{
    int length = 16;      // steps
    bool hasContent = false;
    std::optional<bool> hasStoredSteps; // includes inactive and parameter-only cells, checked when the scene needs it
    std::uint16_t tracksWithTriggers = 0;
    std::uint64_t revision = ~std::uint64_t {};
    std::array<base::StepMask, base::kTracks> triggers {}; // bit s: step s of the track has a trigger (steps 0–127)
    FollowRuleView follow {};                              // FOLLOW ACTIONS: the pattern's rule
    std::array<FollowRuleView, base::kTracks> trackFollow {}; // … and each track's
};
struct SceneSlot
{
    std::string_view name;
    bool hasContent = false;
    std::array<ScenePattern, base::kPatterns> patterns {};
    FollowRuleView follow {}; // FOLLOW ACTIONS: the scene's rule
    std::uint64_t revision = ~std::uint64_t {};
    std::uint16_t loadedTracks = 0;
    std::uint16_t tracksWithTriggers = 0;
    std::uint16_t loopingTracks = 0;
    std::array<int, base::kTracks> trackColours {};
};
struct SceneClipboard
{
    enum class Kind : std::uint8_t { None, Scene, Pattern, Sequence, Track };
    Kind kind = Kind::None;
    int scene = 0, pattern = 0, track = -1; // 0-based, track -1 means all tracks
    int firstStep = 0, steps = 0;
};
struct SceneManagerView
{
    std::span<const SceneSlot> scenes {};
    SceneClipboard clipboard;
    int pendingScene = -1, pendingPattern = -1; // the switch the engine has queued (0-based), -1 none
    int playScene = -1, playPattern = -1;       // the pattern the engine is on (0-based), -1 no engine
    int playStep = -1;                          // the step heard in it (0-based); stopped: where PLAY starts, step 0
    bool queueHandled = false;                  // a commit while playing is queued by the engine (else applied now)
    std::uint32_t revision = 0;                  // bumped when the scene data is refreshed
    // PASTE checks the full stored destination on demand. A negative pattern means the entire scene.
    std::function<bool(int scene0, int pattern0)> occupied;
    std::uint64_t copyNumber = 0; // invalidate an open overwrite question if the clipboard changes
    // SCENE NAME (text, which a UiCommand cannot carry): renames scene `scene0`, one undo step.
    std::function<void(int scene0, std::string_view name)> setName;
};
} // namespace gui::screens
