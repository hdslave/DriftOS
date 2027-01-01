#include "surface/StepKeys.h"

#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace surface
{
StepKeys::StepKeys(domain::Performer& perf, ShellPort& shell) noexcept : perf_(perf), shell_(shell) {}

int StepKeys::shownScene() const noexcept
{
    return mode_ == KeyMode::ScenePatterns ? chosenScene_ : perf_.currentScene();
}

int StepKeys::bars() const noexcept
{
    return base::barCount(perf_.patternLength(perf_.currentScene(), perf_.currentPattern()));
}

int StepKeys::shownBar() const noexcept
{
    return shell_.barSelection().shown() + 1;
}

int StepKeys::maxBars() const noexcept
{
    return model::maxBars(perf_.barMode());
}

void StepKeys::syncBars() noexcept
{
    auto& selection = shell_.barSelection();
    const bool forceFollow = sequenceFollow_ == base::SequenceFollow::On;
    selection.setFollows(forceFollow || (sequenceFollow_ == base::SequenceFollow::Auto &&
                                        perf_.barMode() == model::BarMode::Eight), forceFollow);
    selection.setCount(bars());
}

void StepKeys::setPlayStep(int step) noexcept
{
    syncBars();
    shell_.barSelection().followStep(step, shell_.sequenceStepHeld());
}

void StepKeys::select(int scene, int pattern)
{
    if (scene != perf_.currentScene() && shell_.askSceneTempo(scene, pattern))
        return;
    perf_.requestPattern(scene, pattern);
}

void StepKeys::sceneKey(bool pressed)
{
    if (pressed)
    {
        presses_.fill({});
        patternsDown_ = 0;
        mode_ = mode_ == KeyMode::Scene || mode_ == KeyMode::ScenePatterns ? KeyMode::Off : KeyMode::Scene;
    }
}

void StepKeys::patternKey(bool pressed, bool shift)
{
    if (! pressed)
    {
        if (patternDown_ && patternUsed_)
            mode_ = modeBeforePattern_; // PATTERN + pad was a clear gesture, not a mode change
        patternDown_ = false;
        return;
    }
    patternDown_ = true;
    patternUsed_ = false;
    presses_.fill({});
    modeBeforePattern_ = mode_;
    loopHeld_ = -1;
    patternsDown_ = 0;
    if (shift)
        mode_ = mode_ == KeyMode::Length ? KeyMode::TrackLength : KeyMode::Length;
    else
        mode_ = mode_ == KeyMode::Pattern || lengthMode() ? KeyMode::Off : KeyMode::Pattern;
}

bool StepKeys::back() noexcept
{
    if (! lengthMode())
        return false;
    mode_ = KeyMode::Off;
    loopHeld_ = -1;
    return true;
}

void StepKeys::knobTurned() noexcept
{
    for (auto& press : presses_)
        if (press.patternStep >= 0)
            press.lockWritten = true;
}

void StepKeys::screenTouched() noexcept
{
    for (auto& press : presses_)
        if (press.patternStep >= 0)
            press.keepLit = true;
}

void StepKeys::scalePad(int pad)
{
    auto held = shell_.takeHeldSteps();
    for (const auto& press : presses_)
        if (press.patternStep >= 0 && press.added)
            held.entered[static_cast<std::size_t>(press.patternStep)] = true;
    const bool taken = held.steps.none() || perf_.padToSteps(pad, held, 1 + std::clamp(shell_.stepEntry(), 0, 2));
    for (auto& press : presses_)
        if (press.patternStep >= 0)
            (taken ? press.lockWritten : press.keepLit) = true;
}

int StepKeys::entrySlice() const
{
    return perf_.padMode() == domain::PadMode::Slice ? shell_.lastSlice() : -1;
}

void StepKeys::patternPressed(int scene, int pattern, bool shift)
{
    if (shift && perf_.hasChain() && perf_.chainScene() == scene)
    {
        perf_.chainNext(scene, pattern); // SHIFT keeps the chain: that pattern next
        return;
    }
    if (patternsDown_ == 0 || scene != pickedScene_) // no key to join
    {
        patternsDown_ = 0;
        pickedScene_ = scene;
        pickedCount_ = 0;
    }
    const auto first = picked_.begin();
    auto last = first + pickedCount_;
    if (pickedCount_ > 1 && ! perf_.hasChain()) // something else ended the chain: only the keys still down go on
        last = std::remove_if(first, last, [this](int p) { return (patternsDown_ >> p & 1u) == 0; });
    patternsDown_ = static_cast<std::uint16_t>(patternsDown_ | (1u << pattern));
    if (std::find(first, last, pattern) != last)
        return; // already in this chain
    const auto at = std::find_if(first, last, [&](int p) { return ! chainAsHeld_ && p > pattern; });
    std::move_backward(at, last, last + 1);
    *at = static_cast<std::uint8_t>(pattern);
    pickedCount_ = static_cast<int>(last - first) + 1;
    if (pickedCount_ == 1)
    {
        perf_.clearChain(); // a single pattern ends the chain
        select(scene, pattern);
        return;
    }
    perf_.setChain(scene, {picked_.data(), static_cast<std::size_t>(pickedCount_)});
}

bool StepKeys::stepKey(int key, bool pressed, double ms, bool shift)
{
    if (key < 1 || key > kKeys)
        return false;
    const int scene = perf_.currentScene(), pattern = perf_.currentPattern();
    switch (mode_)
    {
    case KeyMode::Off:
    {
        auto& press = presses_[static_cast<std::size_t>(key - 1)];
        if (pressed)
        {
            const int step = (shownBar() - 1) * kKeys + key - 1;
            if (shift)
            {
                perf_.copyOrPasteStep(scene, pattern, shell_.selectedTrack(), step);
                return true;
            }
            if (press.patternStep < 0 && step < perf_.patternLength(scene, pattern))
            {
                const int track = shell_.selectedTrack();
                press = {step, scene, pattern, track};
                press.downMs = ms;
                const int entry = 1 + std::clamp(shell_.stepEntry(), 0, 2);
                if (const auto* focus = shell_.stepFocus())
                {
                    press.selection = focus->selection;
                    press.deferredEntry = entry;
                }
                else if (shell_.deferStepEntry())
                    press.deferredEntry = entry;
                else
                    press.added = perf_.setStepTrigger(scene, pattern, track, step, true, entry, entrySlice());
            }
        }
        else if (press.patternStep >= 0)
        {
            const auto target = press;
            press = {};
            if (! target.added && ! target.lockWritten && ! shell_.stepKeyEdited(key) &&
                target.patternStep < perf_.patternLength(target.scene, target.pattern))
            {
                // A tap edits only the part shown at both ends of the press. It must never fall through
                // to clearing the whole step, even when the page closed while the key was held.
                const auto* focus = shell_.stepFocus();
                if (target.selection != 0 || focus != nullptr)
                {
                    if (! focus || focus->selection != target.selection || target.keepLit || ms - target.downMs >= kLongHoldMs ||
                        target.scene != scene || target.pattern != pattern || target.track != shell_.selectedTrack())
                        return false;
                    shell_.toggleFocusedStep(target.patternStep, target.deferredEntry);
                    return false;
                }
                if (target.deferredEntry)
                {
                    if (target.scene != scene || target.pattern != pattern || target.track != shell_.selectedTrack() ||
                        ! shell_.deferStepEntry())
                        return false;
                    if (perf_.setStepTrigger(scene, pattern, target.track, target.patternStep, true,
                                             target.deferredEntry, entrySlice()))
                        return false;
                }
                if (target.keepLit || ms - target.downMs >= kLongHoldMs)
                    return false;
                perf_.setStepTrigger(target.scene, target.pattern, target.track, target.patternStep, false, 1);
            }
        }
        return false; // the shell sees the step keys too (hold + turn = a lock)
    }
    case KeyMode::Pattern:
        patternsDown_ = static_cast<std::uint16_t>(patternsDown_ & ~(1u << (key - 1))); // (a press: a lost release)
        if (pressed)
            patternPressed(scene, key - 1, shift);
        return true;
    case KeyMode::Scene:
        if (pressed)
        {
            chosenScene_ = key - 1; // stage 2: the keys show that scene's patterns
            mode_ = KeyMode::ScenePatterns;
        }
        return true;
    case KeyMode::ScenePatterns:
        if (pressed)
            select(chosenScene_, key - 1);
        return true;
    case KeyMode::Length:
        if (pressed)
            perf_.setPatternLength(scene, pattern, (bars() - 1) * kKeys + key);
        return true;
    case KeyMode::TrackLength:
    {
        const int step = (shownBar() - 1) * kKeys + key - 1;
        if (! pressed)
        {
            if (loopHeld_ >= 0 && loopHeld_ % kKeys == key - 1)
                loopHeld_ = -1;
            return true;
        }
        if (step >= perf_.patternLength(scene, pattern))
            return true;
        const int track = shell_.selectedTrack();
        if (loopHeld_ >= 0 && loopHeld_ != step) // held + pressed: the loop between the two
            perf_.setTrackLoop(scene, pattern, track, std::min(loopHeld_, step), std::abs(step - loopHeld_) + 1);
        else
        {
            perf_.setTrackLoop(scene, pattern, track, 0, step + 1); // steps 1 … k
            loopHeld_ = step;
        }
        return true;
    }
    }
    return false;
}

bool StepKeys::barKey(int bar)
{
    if (bar < 1 || bar > maxBars())
        return false;
    if (mode_ == KeyMode::Length)
        perf_.setPatternLength(perf_.currentScene(), perf_.currentPattern(), bar * kKeys);
    else
        shell_.barSelection().select(bar - 1);
    syncBars();
    return true;
}

void StepKeys::lamps(LampFrame& f, int playStep, double beatPhase, bool playing, bool showMotion,
                     PadPalette palette) const noexcept
{
    const int curScene = perf_.currentScene(), curPattern = perf_.currentPattern();
    const int pendPattern = perf_.pendingPattern();
    const int pendScene = pendPattern >= 0 ? perf_.pendingScene() : -1;
    std::array<SlotState, kKeys> slots {};
    std::array<LedColour, kKeys> colours {};
    const int playingBar = playing && playStep >= 0 ? playStep / kKeys + 1 : 0;
    if (perf_.barMode() == model::BarMode::Four)
        stockBarLamps(bars(), shownBar(), playingBar, beatPhase, mode_ == KeyMode::Length, f);
    else
        barLamps(bars(), shownBar(), playingBar, beatPhase, mode_ == KeyMode::Length, f);
    switch (mode_)
    {
    case KeyMode::Length: lengthModeLamps(f); return;
    case KeyMode::TrackLength:
    {
        const int track = shell_.selectedTrack();
        const auto [first, steps] = perf_.trackLoop(curScene, curPattern, track);
        const int length = perf_.patternLength(curScene, curPattern), bar0 = shownBar() - 1;
        std::uint16_t inLoop = 0, ends = 0;
        for (int k = 0; k < kKeys; ++k)
        {
            const int step = bar0 * kKeys + k;
            if (step >= length || step < first || step >= first + steps)
                continue;
            inLoop = static_cast<std::uint16_t>(inLoop | (1u << k));
            if (step == first || step == first + steps - 1)
                ends = static_cast<std::uint16_t>(ends | (1u << k));
        }
        trackLengthLamps(inLoop, ends, ledColour(perf_.track(curScene, track).colour, palette), f);
        return;
    }
    case KeyMode::Scene:
        for (int s = 0; s < kKeys; ++s)
        {
            const auto i = static_cast<std::size_t>(s);
            colours[i] = ledColour(perf_.sceneColour(s), palette);
            slots[i] = s == curScene                ? SlotState::Current
                       : s == pendScene             ? SlotState::Pending
                       : perf_.sceneHasContent(s) ? SlotState::Recorded
                                                    : SlotState::Empty;
        }
        slotStepLamps(slots, colours, f);
        return;
    case KeyMode::Pattern:
    case KeyMode::ScenePatterns:
    {
        const int shown = shownScene();
        const auto content = perf_.patternContent(shown);
        for (int q = 0; q < kKeys; ++q)
        {
            const auto i = static_cast<std::size_t>(q);
            colours[i] = ledColour(perf_.sceneColour(shown), palette);
            slots[i] = shown == curScene && q == curPattern   ? SlotState::Current
                       : shown == pendScene && q == pendPattern ? SlotState::Pending
                       : perf_.chainNextIs(shown, q)            ? SlotState::Pending
                       : perf_.chained(shown, q)                ? SlotState::Chained
                       : (content >> q & 1u) != 0               ? SlotState::Recorded
                                                                : SlotState::Empty;
        }
        slotStepLamps(slots, colours, f);
        return;
    }
    case KeyMode::Off: break;
    }
    // Step entry: the shown bar of the selected track (UI-153), the playing step white.
    const int track = shell_.selectedTrack();
    const int length = perf_.patternLength(curScene, curPattern);
    const int bar0 = shownBar() - 1;
    std::array<std::uint8_t, kKeys> trig {};
    const auto* focus = shell_.stepFocus();
    if (focus != nullptr)
        showMotion = false; // no motion or lock indication for other parts
    std::uint16_t locked = 0;
    std::uint16_t motion = showMotion ? perf_.recordedMotionKeys(curScene, curPattern, track, bar0) : 0;
    for (int k = 0; k < kKeys; ++k)
    {
        const int step = bar0 * kKeys + k;
        if (step >= length)
            break;
        const auto bit = static_cast<std::uint16_t>(1u << k);
        if (focus != nullptr && (focus->hits & bit) == 0)
            continue;
        const int trigger = perf_.stepTrig(curScene, curPattern, track, step);
        trig[static_cast<std::size_t>(k)] = static_cast<std::uint8_t>(trigger);
        if (focus == nullptr && perf_.hasLocks(curScene, curPattern, track, step))
            locked |= bit;
        if (showMotion && (trigger == 3 || (locked & bit) != 0))
            motion |= bit;
    }
    const int play = playing && playStep >= 0 && playStep / kKeys == bar0 ? playStep % kKeys + 1 : 0;
    const int colour = focus != nullptr ? focus->colour : perf_.track(curScene, track).colour;
    sequenceStepLamps(trig, locked, motion, ledColour(colour, palette), play, f);
}
} // namespace surface
