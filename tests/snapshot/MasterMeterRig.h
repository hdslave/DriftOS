// A shell with MASTER METER's and STEREO IMAGE's views behind it, for their snapshot tests: demo() fills
// "meter.master" as the app would, StereoDemo.h fills "meter.stereo".
#pragma once

#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/mixer/MasterMeterParams.h"
#include "gui/screens/mixer/MasterMeterView.h"
#include "snapshot/Fixture.h"
#include "snapshot/LocalColumns.h"
#include "snapshot/Snapshot.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace meterrig
{
using gui::screens::MasterMeterView;

inline snapshot::LocalColumn meterLocal(std::string_view key)
{
    const auto* p = gui::screens::meterParam(key);
    return p != nullptr ? snapshot::LocalColumn {&p->column, p->defaultValue} : snapshot::LocalColumn {};
}
using hal::Control;
using Kind = hal::ControlEvent::Kind;

struct Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource table;
    snapshot::LocalSource values {table, &meterLocal};
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // command ids
    std::map<std::string, int, std::less<>> last; // the `a` each came with last
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;
    float scale = 1.0f; // the surface the frames are drawn for: the canvas (0.625: the panel)
    MasterMeterView view;
    std::vector<float> momentary, shortTerm;
    std::vector<double> energies; // the history's steps

    Rig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views[std::string(gui::screens::kMasterMeterView)] = &view;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sent.push_back(std::string(c.id));
            last[std::string(c.id)] = c.a;
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        demo();
        settle();
    }
    ~Rig() { shell.reset(); }
    Rig(const Rig&) = delete;
    Rig& operator= (const Rig&) = delete;

    const gui::DrawList& settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now, scale);
        }
        return dl;
    }
    // The loudness of `steps` 100 ms steps into the history, read as the engine reads them: MOMENTARY the mean energy
    // of the last 4, SHORT TERM of the last 30.
    void history(const std::vector<float>& steps)
    {
        energies.clear();
        for (const float l : steps)
            energies.push_back(std::pow(10.0, static_cast<double>(l) / 10.0));
        momentary.clear();
        shortTerm.clear();
        view.distribution = {};
        view.distributionMax = 0;
        const auto count = static_cast<int>(energies.size());
        for (int i = 0; i < count; ++i)
        {
            momentary.push_back(mean(i - 3, i + 1));
            shortTerm.push_back(mean(i - 29, i + 1));
            const int bin = static_cast<int>(shortTerm.back() - MasterMeterView::kDistributionLow);
            if (bin >= 0 && bin < MasterMeterView::kDistributionBins)
                ++view.distribution[static_cast<std::size_t>(bin)];
        }
        view.historyMomentary = momentary.data();
        view.historyShortTerm = shortTerm.data();
        view.historyCapacity = view.historyCount = count;
        view.historyHead = 0;
        view.historyTotal = static_cast<std::uint32_t>(count);
    }
    // The mean loudness of the steps from `from` up to `to`, as far as there are any.
    float mean(int from, int to) const
    {
        from = std::max(from, 0);
        to = std::min(to, static_cast<int>(energies.size()));
        double sum = 0.0;
        for (int i = from; i < to; ++i)
            sum += energies[static_cast<std::size_t>(i)];
        return static_cast<float>(10.0 * std::log10(sum / (to - from)));
    }
    // A loop at 120 BPM, -14.2 LUFS over all, with a quieter break: every beat rises in one step and dies away.
    static std::vector<float> loop(int steps)
    {
        std::vector<float> out;
        for (int i = 0; i < steps; ++i)
        {
            constexpr float beat[] = {0.0f, -2.5f, -6.0f, -8.5f, -10.0f};
            const float t = static_cast<float>(i) * 0.1f, level = t >= 12.0f && t < 17.0f ? -8.0f : 0.0f;
            const bool accent = i / 5 % 4 == 0;
            out.push_back(level + beat[i % 5] + (accent ? 2.0f : 0.0f) + 0.8f * std::sin(t * 0.7f));
        }
        double sum = 0.0;
        int counted = 0;
        for (int i = 0; i < steps; ++i)
            if (i < 120 || i >= 170) // the gate leaves the break out
            {
                sum += std::pow(10.0, static_cast<double>(out[static_cast<std::size_t>(i)]) / 10.0);
                ++counted;
            }
        const auto offset = static_cast<float>(-14.2 - 10.0 * std::log10(sum / counted));
        for (auto& l : out)
            l += offset;
        return out;
    }
    void demo()
    {
        history(loop(300)); // 30 s; the filter takes 1.8 dB off
        for (const auto n : view.distribution)
            view.distributionMax = std::max(view.distributionMax, n);
        view.live = view.accumulating = true;
        const float pre[2] = {-6.8f, -7.1f}, post[2] = {-8.6f, -8.9f};
        for (int c = 0; c < 2; ++c)
        {
            auto& a = view.taps[0];
            a.peakDb[c] = pre[c] + 4.0f;
            a.holdDb[c] = pre[c] + 5.2f;
            a.rmsDb[c] = pre[c] - 6.0f;
            a.maxDb[c] = -0.4f;
            auto& b = view.taps[1];
            b.peakDb[c] = post[c] + 4.0f;
            b.holdDb[c] = post[c] + 5.0f;
            b.rmsDb[c] = post[c] - 6.0f;
            b.maxDb[c] = -2.1f;
            view.taps[2] = b;
        }
        view.truePeakDb[0] = -1.9f;
        view.truePeakDb[1] = -2.2f;
        view.truePeakMaxDb = -1.3f;
        view.overs = 0;
        view.correlation = 0.72f;
        view.correlationValid = true;
        view.momentary = momentary.back();
        view.shortTerm = shortTerm.back();
        view.integrated = -14.2f;
        view.momentaryMax = *std::max_element(momentary.begin() + 3, momentary.end());
        view.shortTermMax = *std::max_element(shortTerm.begin() + 29, shortTerm.end());
        view.range = 6.4f;
        view.rangeValid = true;
        view.filter = MasterMeterView::Filter::Master;
        view.filterDeltaDb = -1.8f;
        view.filterDeltaValid = true;
        view.outputDeltaDb = 0.0f;
        view.outputDeltaValid = true;
        view.programSeconds = 30.0;
        ++view.serial;
    }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        now += 1;
        shell->dispatch({Kind::Touch, Control::Screen, gui::touch::kDown, 0, 0, lx, ly}, now);
        now += 1;
        shell->dispatch({Kind::Touch, Control::Screen, gui::touch::kUp, 0, 0, lx, ly}, now);
        settle();
    }
    long count(std::string_view id) const { return std::count(sent.begin(), sent.end(), id); }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
};
} // namespace meterrig
