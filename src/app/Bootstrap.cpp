#include "app/Bootstrap.h"

#include "app/AnalogFilterCv.h"

#include "app/ControllerHost.h"
#include "app/DeckHost.h"
#include "app/DevConsole.h"
#include "app/Document.h"
#include "app/DriftNetRoute.h"
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/FirstFrameReceipt.h"
#include "app/StartLog.h"
#include "app/PackagedFile.h"
#include "app/PowerHost.h"
#include "app/ProjectAudioReady.h"
#include "app/PresetsRoot.h"
#include "audio/bridge/MasterRateConverter.h"
#include "app/GuiHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/SampleHost.h"
#include "app/SampleVolumes.h"
#include "app/SavePlace.h"
#include "app/SettingsValues.h"
#include "app/StandbyHandoff.h"
#include "app/StickPlugins.h"
#include "app/ThermalWatch.h"
#include "app/StripLive.h"
#include "app/Loop.h"
#include "app/Settings.h"
#include "app/TestTone.h"
#include "app/UtilitySync.h"
#include "app/WaveTables.h"
#include "app/WebDisplay.h"
#include "base/Log.h"
#include "base/os/Cpu.h"
#include "base/os/File.h"
#include "base/os/Os.h"
#include "base/os/PagedFile.h"
#include "base/os/Process.h"
#include "base/os/Signals.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/simd/F32x4.h"
#include "base/threads/Spawn.h"
#include "gui/film/Player.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/theme/ThemeArt.h"
#include "plugin/clap/Instance.h"
#include "plugin/lv2/Metadata.h"
#include "services/store/FreezeFiles.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace app
{
namespace
{
// POWER is off and the unit is not: past these the program ends as ready for the standby, wherever it hangs. Writes
// that go on are waited for: a while until the UI takes the switch, as they can be anyone's (a recording), then as a
// save.
constexpr auto kWrittenToDisks = [] () noexcept { return base::os::diskTraffic().written; };
constexpr base::os::ExitLimit kPowerUnansweredLimit {30, 60, kWrittenToDisks};
constexpr base::os::ExitLimit kPowerLimit {30, 300, kWrittenToDisks};
constexpr base::os::ExitLimit kPowerCloseLimit {15}; // closing down once everything is written: well under one normally
constexpr int kPowerCutSeconds = 20;                 // from the panel's standby to the power cut, without a launcher

std::string get(const hal::PlatformSettings& s, const std::string& key, std::string fallback = {})
{
    const auto it = s.find(key);
    return it == s.end() ? std::move(fallback) : it->second;
}

// Launch settings written before the rename to DriftNet keep working. A new key wins over its old spelling.
void renameLegacySettings(hal::PlatformSettings& s)
{
    constexpr std::pair<const char*, const char*> kRenamed[] {
        {"spante", "driftnet"}, {"spante_interface", "driftnet_interface"}, {"spante_tai_offset", "driftnet_tai_offset"}};
    for (const auto& [old, current] : kRenamed)
        if (auto it = s.find(old); it != s.end())
        {
            if (! s.contains(current))
                s.emplace(current, it->second);
            s.erase(it);
        }
}

double getNumber(const hal::PlatformSettings& s, const std::string& key, double fallback)
{
    const auto it = s.find(key);
    if (it == s.end())
        return fallback;
    double v = fallback;
    const auto* b = it->second.data();
    const auto r = std::from_chars(b, b + it->second.size(), v);
    return r.ec == std::errc {} ? v : fallback;
}

base::LogLevel levelFrom(const std::string& name)
{
    if (name == "debug")
        return base::LogLevel::Debug;
    if (name == "warn")
        return base::LogLevel::Warn;
    if (name == "error")
        return base::LogLevel::Error;
    return base::LogLevel::Info;
}

void listAudio(hal::Platform& platform)
{
    for (const auto& d : platform.audio().list())
    {
        std::printf("%-32s %s\n", d.id.c_str(), d.name.c_str());
        for (const auto& l : d.layouts)
            std::printf("    %8.0f Hz  in %2d  out %2d\n", l.rate, l.inputChannels, l.outputChannels);
    }
}

std::string describeMidi(hal::Platform& platform)
{
    std::string out;
    for (const auto& p : platform.midi().list())
        out += p.id + "  " + p.name + (p.input ? "  in" : "") + (p.output ? "  out" : "") + "\n";
    return out.empty() ? std::string("no MIDI ports\n") : out;
}

const char* defaultAudioDevice(const hal::Platform& platform)
{
    return platform.id() == "headless" ? "null" : "default";
}

// The glyph atlases: the "resources" setting, else resources/ next to the program or up to three levels above it (an
// installed tree, a build tree), else the working directory's.
std::string atlasDirectory(const hal::PlatformSettings& settings)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (const auto r = get(settings, "resources"); ! r.empty())
        return (fs::path(r) / "atlas").string();
    if (const auto exe = base::os::executablePath(); ! exe.empty())
    {
        auto dir = fs::path(exe).parent_path();
        for (int up = 0; up < 5 && ! dir.empty(); ++up, dir = dir.parent_path())
        {
            for (const char* sub : {"resources/atlas", "share/driftos/resources/atlas"})
                if (fs::is_directory(dir / sub, ec))
                    return (dir / sub).string();
            if (dir == dir.parent_path())
                break;
        }
    }
    return "resources/atlas";
}
} // namespace

int run(hal::PlatformSettings settings)
{
    StartLog startLog;
    if (settings.contains("help"))
    {
        std::fputs(usage(), stdout);
        return 0;
    }
    mergeSettingsEnvironment(settings);
    if (const auto config = get(settings, "config"); ! config.empty())
        if (auto r = mergeConfigFile(config, settings); ! r)
        {
            std::fprintf(stderr, "driftos: %s: %s\n", r.error().message.c_str(), config.c_str());
            return 2;
        }
    renameLegacySettings(settings);

    // Before any thread exists: termination signals become a pollable handle for the UI loop.
    base::os::TerminationRequests termination;
    auto& log = base::Log::instance();
    log.setLevel(levelFrom(get(settings, "log_level", "info")));
    static const char* crashContext = "start-up";
    base::os::installCrashReporter(2, &crashContext);

    auto created = hal::createPlatform(settings);
    if (! created)
    {
        APP_LOG_ERROR("app", "%s (%s)", created.error().message.c_str(), created.error().detail.c_str());
        return 1;
    }
    auto& platform = *created.value();
    const auto paths = platform.storage().paths();
    // The UTILITY settings (machine preferences; the project-stored ones through the bus), shared by the GUI and the
    // subsystems that follow them (read before the audio opens: AFS RETURN asks for inputs).
    const auto settingsFile = paths.data.empty() || get(settings, "document", "1") == "0"
                                  ? std::filesystem::path {}
                                  : std::filesystem::path(paths.data) / "System" / "settings.txt"; // document=0: none
    SettingsValues utility(settingsFile);

    const bool unit = platform.id() == "imx6";
    const auto bootStick = base::os::environment("BOOTMENU_STICK").value_or("");
    auto mount = std::filesystem::path(bootStick).lexically_normal();
    if (! mount.has_filename()) // "/mnt/emmc/sp16boot/" is the same folder
        mount = mount.parent_path();
    const auto bootUsbRoot = unit && mount.is_absolute() && mount != mount.root_path()
                                 ? mount : std::filesystem::path {};
    // SAVE TO (UTILITY › SYSTEM): what follows asks it where new files go.
    const auto savePlace = std::make_shared<const SavePlace>(
        bootUsbRoot, [&platform] { return platform.storage().volumes(); },
        [&utility] { return utility.get(SavePlace::kSetting, 0) > 0.5f; }, SavePlace::kStickMount,
        get(settings, "internal_disk", "/mnt/emmc"));
    const auto volumeLocations = [&platform, &paths, &savePlace] {
        return sampleLocations(platform.storage().volumes(), paths.data, savePlace->stickRoot());
    };
    const std::vector<std::filesystem::path> olderData(paths.older.begin(), paths.older.end());
    const std::filesystem::path shared = paths.shared.empty() ? paths.data : paths.shared;
    std::map<std::string, std::string, std::less<>> audioOverrides;
    if (unit)
    {
        for (const std::string key : {"audio_filter_return_headroom", "audio_aux_headroom", "dsp_threads",
                                      "dsp_adaptive", "dither", "audio_diagnostics"})
        {
            if (const auto it = settings.find(key); it != settings.end())
                audioOverrides.emplace(key, it->second);
            else
            {
                const bool enabled = utility.get(key, 0) >= 0.5f;
                // ON permits the normal pinned-core / compatible-device policy for the helper and adaptive split.
                if (! enabled || (key != "dsp_threads" && key != "dsp_adaptive"))
                    settings.emplace(key, enabled ? "1" : "0");
            }
        }
        platform.configureInternalAudio(settings);
    }
    if (unit && get(settings, "audio_diagnostics") == "1")
        settings.try_emplace("log_file", "1");
    if (! paths.logs.empty() && settings.contains("log_file"))
        log.openFile(get(settings, "log_file") == "1" ? paths.logs + "/driftos.log" : get(settings, "log_file"));

    APP_LOG_INFO("app", "DriftOS %s on %s: %s", APP_VERSION, base::os::osName(), platform.describe().c_str());
    APP_LOG_INFO("app", "cpu: %s, %d cores, simd %s", base::os::cpuModel().c_str(), base::os::coreCount(),
                 base::simd::backendName());

    // Frozen plug-in tracks' working recordings: on the data volume, beside the projects (on the unit /tmp is a RAM
    // disk); the folders of earlier runs that no process holds are removed.
    {
        const auto freezeRoot =
            paths.cache.empty() ? std::filesystem::path{} : std::filesystem::path(paths.cache) / "freeze";
        const int stale = services::store::freeze::setWorkingRoot(freezeRoot);
        APP_LOG_INFO("app", "freeze recordings: %s (%d earlier folders removed)",
                     freezeRoot.empty() ? "system temp folder" : freezeRoot.c_str(), stale);
    }

    startLog.step("platform");
    if (settings.contains("list_audio"))
    {
        listAudio(platform);
        return 0;
    }
    if (settings.contains("list_midi"))
    {
        std::fputs(describeMidi(platform).c_str(), stdout);
        return 0;
    }

    // System tuning, then every thread is spawned with the fitted map.
    auto& map = platform.threadMap();
    map = platform.tuning().threadMap();
    const auto tuning = platform.tuning().apply(map);
    if (map[base::threads::Role::Ui].cores != 0)
    {
        const auto ui = base::threads::adopt(map, base::threads::Role::Ui);
        APP_LOG_DEBUG("tuning", "UI thread (pinned=%d niced=%d)", ui.pinned ? 1 : 0, ui.niced ? 1 : 0);
    }
    const auto logTuning = [](std::string_view text) {
        while (! text.empty())
        {
            const auto nl = text.find('\n');
            const auto line = text.substr(0, nl);
            APP_LOG_INFO("tuning", "%.*s", static_cast<int>(line.size()), line.data());
            text = nl == std::string_view::npos ? std::string_view {} : text.substr(nl + 1);
        }
    };
    logTuning(tuning.text);
    APP_LOG_DEBUG("tuning", "thread map: %s", map.describe().c_str());
    startLog.step("tuning");

    // The first picture needs the glyph atlas and a backdrop. The unit's screen has one size, so they are unpacked there
    // beside the start. Without the thread, the first picture does it.
    gui::GlyphAtlas readyAtlas;
    base::os::Thread artwork;
    if (unit && get(settings, "gui", "1") != "0")
        if (auto worker = base::threads::spawn(map, base::threads::Role::Worker, [&readyAtlas, dir = atlasDirectory(settings)] {
                std::string error; // told by the first picture, which tries again
                (void) readyAtlas.loadFrom(dir, gui::GlyphAtlas::kScales[0], error);
                gui::theme::unpackBackdrops();
            }, "artwork"))
            artwork = std::move(worker.value());

    // Only an explicit preview asks for the film. Older sticks with boot_film=1 still go straight to HOME.
    FirstFrameReceipt firstFrame(base::os::environment(FirstFrameReceipt::kVariable).value_or(""));
    std::filesystem::path filmFile;
    if (previewBootFilm(settings, unit))
        filmFile = packagedResource(unit ? bootStick : "", std::filesystem::path(atlasDirectory(settings)).parent_path(),
                                    "film/driftos-boot.film");
    std::unique_ptr<gui::film::Player> film;
    if (! filmFile.empty() && utility.get("ui.bootFilm", 0) >= 0.5f)
    {
        gui::film::Player::Options options;
        options.sixteenBit = unit;
        constexpr int kUnderLauncher = 20; // pictures: with the film's own static, 0.93 s
        options.stillRepeats = firstFrame.wanted() ? kUnderLauncher : 0;
        film = std::make_unique<gui::film::Player>(filmFile.string(), map, options);
    }

    // Audio.
    hal::AudioRequest request;
    request.id = get(settings, "audio_device", defaultAudioDevice(platform));
    // Keep the hardware-tested buffer profile for the internal codecs. Larger profiles are explicit settings.
    const bool internalCodecs = unit && (request.id == "default" || request.id == "int");
    const bool djs1000 = platform.board().id == "djs1000";
    const bool sp16Codecs = internalCodecs && ! djs1000;
    request.rate = getNumber(settings, "audio_rate", 44100.0);
    request.periodFrames = static_cast<int>(getNumber(settings, "audio_period", sp16Codecs ? 64 : 256));
    request.periods = static_cast<int>(getNumber(settings, "audio_periods", sp16Codecs ? 2 : 3));
    if (unit)
    {
        // UTILITY's BUFFER SIZE is for the SP-16's own codecs and gives way to a launch setting of either number.
        if (sp16Codecs && ! settings.contains("audio_period") && ! settings.contains("audio_periods"))
        {
            const auto size = codecBuffer(utility.get("audio_buffer", 0));
            request.periodFrames = size.frames;
            request.periods = size.periods;
        }
        else
            audioOverrides.emplace("audio_buffer", "NO AUDIO"); // what it opens with, below
    }
    // Inputs: on the unit (a board with LINE IN) all of them (LINE IN, the filter's return); on a desktop (a
    // microphone) only when asked for.
    const bool boardInputs = unit && platform.board().has(hal::InputPort::LineIn);
    // On a computer the analog filter's return (UTILITY AFS RETURN with AFS SEND, both set) needs them too.
    const bool loopInputs = utility.get("audio.in.afsReturn", 0) > 0.5f && utility.get("audio.out.afsSend", 0) > 0.5f;
    request.inputChannels = static_cast<int>(getNumber(settings, "audio_inputs", boardInputs || loopInputs ? -1 : 0));
    request.outputChannels = static_cast<int>(getNumber(settings, "audio_outputs", -1));
    // The device callback: the engine, or a sine for a quick output check (test_tone=<Hz>).
    const double toneHz = getNumber(settings, "test_tone", 0.0);
    TestTone tone(toneHz);
    std::unique_ptr<driftnet::Route> ethernet;
    std::optional<std::string> networkOverride;
    if (settings.contains("driftnet"))
    {
        networkOverride = get(settings, "driftnet");
        audioOverrides.emplace("driftnet.mode", networkOverride->empty() ? "off" : *networkOverride);
    }
    std::unique_ptr<hal::AudioDevice> audio;
    // The samples (declared before the engine: the pool outlives the engine's references). $Bundle follows the
    // document, which exists only further down.
    std::unique_ptr<Document> document;
    SampleHost samples(map, std::filesystem::path(paths.data), // $Lib = the data root (Samples/, Recordings/, …)
                       [&document]
                       { return document ? document->bundle() : std::filesystem::path {}; }, bootUsbRoot, olderData, savePlace);
    // The CLAP libraries (app/PluginHost) outlive the engine: its queues may still hold plug-ins to release.
    plugin::clap::DsoRegistry clapLibraries;
    std::unique_ptr<EngineHost> engine;
    hal::AudioFormat format;
    if (auto opened = platform.audio().open(request))
    {
        audio = std::move(opened.value());
        format = audio->format();
        if (const auto it = audioOverrides.find("audio_buffer"); it != audioOverrides.end())
            it->second = std::to_string(format.periodFrames) + " x " + std::to_string(format.periods);
    }
    else
        APP_LOG_ERROR("audio", "%s: %s (%s) — running without sound", request.id.c_str(),
                      opened.error().message.c_str(), opened.error().detail.c_str());
    startLog.step("audio open");
    // A master off 44.1 kHz (a 48 kHz-only card, a JACK server at 48/96 kHz) gets the fixed-ratio converter in front of
    // the engine (plan §8.6), which then runs at 44.1 kHz as everywhere.
    std::unique_ptr<audio::MasterRateConverter> converter;
    const bool convert = audio && audio::MasterRateConverter::needed(format.rate);
    // Without a device the engine still runs the model (the GUI's state), only not the sound.
    auto channelMap = EngineHost::ChannelMap::Desktop;
    if (audio && audio->info().kind == hal::AudioDeviceKind::Internal)
        channelMap = djs1000 ? EngineHost::ChannelMap::MainPhones : EngineHost::ChannelMap::UnitCodecs;
    const double loopLatency = getNumber(settings, "afs_loop_latency_frames", 0.0);
    const int loopLatencyFrames = loopLatency > 0 && loopLatency <= 65536 ? static_cast<int>(loopLatency) : 0;
    engine = std::make_unique<EngineHost>(audio ? format.outputChannels : 2, audio ? format.inputChannels : 0,
                                          convert ? base::kEngineRate : (audio ? format.rate : request.rate),
                                          channelMap, loopLatencyFrames, audio && audio->analogLoop() != nullptr);
    auto& stretchBank = engine->engine().stretchBank();
    auto machineRevision = utility.revision();
    const auto syncMachineSettings = [&] {
        if (auto* panel = platform.panel(); panel && panel->caps().padPressure)
            panel->setPadCurve(static_cast<int>(std::lround(utility.get("pads.threshold", 0))),
                               static_cast<int>(std::lround(utility.get("pads.sensitivity", 0))));
        const auto name = stretchBackend(&utility);
        if (name != stretchBank.selected())
            stretchBank.select(name);
    };
    syncMachineSettings();
    const auto sceneProgram = get(settings, "as1_scene_program", "changed");
    using engine::midi_rt::As1SceneProgram;
    if (sceneProgram == "hold")
        engine->engine().midi().setAs1SceneProgram(As1SceneProgram::Hold);
    else if (sceneProgram == "always")
        engine->engine().midi().setAs1SceneProgram(As1SceneProgram::Always);
    if (convert)
    {
        converter = std::make_unique<audio::MasterRateConverter>(*engine);
        APP_LOG_INFO("audio", "the device runs at %.0f Hz: fixed-ratio converter to the %.0f Hz engine", format.rate,
                     base::kEngineRate);
    }
    startLog.step("engine");
    logTuning(platform.tuning().finish()); // the program is in memory from here on
    startLog.step("memory lock");
    samples.attach(*engine);
    // TIME STRETCH WAVE's tables: built on the samples' workers, installed per scene and track (app/WaveTables.h).
    WaveTables waveTables(samples.workers(), samples.tracks(), engine->bridge());
    // BROWSE's INTERNAL and USB sample folders (the unit's stock disk, sticks), before the resumed project loads its
    // samples; the frame below follows plugged / pulled volumes.
    samples.setVolumes(volumeLocations(), nullptr);
    double volumesAtMs = 0;

    // The standby (POWER, AUTO STANDBY): saved, then the launcher switches the unit off.
    StandbyHandoff standby(base::os::environment(StandbyHandoff::kVariable).value_or(""),
                           djs1000 ? "" : base::os::environment(StandbyHandoff::kKeepTimerVariable).value_or(""));
    if (auto* panel = platform.panel())
    {
        // On the panel's thread: POWER works while the UI hangs, or while the program is still starting.
        if (platform.caps().standby)
        {
            base::os::startExitWatch();
            panel->setPowerHook([receipt = standby.receipt()](bool off) {
                if (off)
                    base::os::exitOnCrash(StandbyHandoff::kExitCode, kPowerUnansweredLimit, receipt);
                else
                    base::os::cancelExitOnCrash();
            });
        }
        if (auto r = engine->attachPanel(*panel); ! r) // the pads' fast path to the engine (plan §7.3)
            APP_LOG_WARN("input", "panel: %s", r.error().message.c_str());
        else if (const auto usb = platform.storage().usbMedia(); ! usb.verified || ! usb.roots.empty())
        {
            // The first normal lamp frame comes after project resume and plug-in discovery.
            panel->setLamp(hal::Control::UsbConnect, {0, 255, 0}, 255);
            panel->commitLamps();
        }
    }

    // The document: the last project (resume), autosave, the save at shutdown. Every applied change reaches the engine
    // (EngineSync), the opened project first. Without a document (document=0): a new project in a bare command bus.
    // BAR MODE (a machine preference): the first install already plays 4 BARS' 64 steps when it is chosen.
    engine->sync().startMaxPatternSteps(maxPatternSteps(&utility));
    std::unique_ptr<edit::CommandBus> scratchBus;
    const bool autosaveAllowed = get(settings, "autosave", "1") != "0";
    const auto fixedAutosaveMs = settings.contains("autosave_interval")
                                     ? std::optional(getNumber(settings, "autosave_interval", 60.0) * 1000.0)
                                     : std::nullopt;
    const auto syncAutosave = [&] {
        if (document)
            document->setAutosave(autosaveChoice(&utility, autosaveAllowed, fixedAutosaveMs));
    };
    if (get(settings, "document", "1") != "0" && ! paths.data.empty())
    {
        Document::Config dc;
        dc.dataDir = paths.data;
        dc.bootUsbRoot = bootUsbRoot;
        dc.olderData = olderData;
        dc.place = savePlace;
        dc.resume = resumesLastProject(&utility, get(settings, "resume", "1") != "0");
        dc.threads = &map;
        document = std::make_unique<Document>(std::move(dc));
        document->setSamples(
            {.sources = [&samples, &utility](const model::Project& p, const std::filesystem::path& bundle)
             { return samples.sources(p, bundle, utility.get(SavePlace::kCopySamples, 1) >= 0.5f); },
             .saved = [&samples](const model::Project& p, const services::library::SavedPaths& copied)
             { samples.saved(p, copied); }});
        samples.projectAway = [&document] { return document && document->projectAway(); };
        samples.tracks().placeBefore = [&bus = document->bus()](const model::SampleRef& ref) { return bus.adoptedFrom(ref); };
        syncAutosave();
    }
    else
        scratchBus = std::make_unique<edit::CommandBus>();
    auto& bus = document ? document->bus() : *scratchBus;
    bus.setApplyHook([sync = &engine->sync()](const edit::ChangeSet& c, const model::Project& p)
                     { sync->apply(c, p); });

    startLog.step("samples");
    // Finish USB discovery on the unit before audio starts. Even a worker's directory walks, probe processes
    // and cache sync can disrupt playback. The pickers and project recall share this scan for the session.
    std::unique_ptr<PluginHost> plugins;
    if (get(settings, "plugins", "1") != "0")
    {
        PluginHost::Options o;
        o.lv2Paths = plugin::lv2::defaultSearchPaths();
        const double ceiling = getNumber(settings, "plugin_dsp_ceiling", unit ? 80.0 : 0.0);
        const double maxActive = getNumber(settings, "plugin_max_active", unit ? 8.0 : 0.0);
        if (ceiling > 0.0 && ceiling <= 100.0)
            o.dspCeiling = static_cast<float>(ceiling / 100.0);
        if (maxActive > 0.0 && maxActive <= 1024.0)
            o.maxActive = static_cast<int>(maxActive);
        o.audioLoad = [&audio] { return audio ? audio->stats().load : 0.0f; };
        // Optional paced loading opens binaries on a worker, then spreads current-scene mounts across UI frames.
        o.threads = &map;
        o.pacedLoading = get(settings, "plugin_load_pacing", "0") == "1";
        const double loadRate = getNumber(settings, "plugin_load_rate", 8192.0);
        const double loadMaxMs = getNumber(settings, "plugin_load_max_ms", 2000.0);
        if (loadRate >= 0.0 && loadRate <= 1048576.0)
            o.pace.bytesPerSecond = static_cast<std::uint64_t>(loadRate * 1024.0);
        if (loadMaxMs >= 0.0 && loadMaxMs <= 60000.0)
            o.pace.maxMs = static_cast<std::uint32_t>(loadMaxMs);
        const double warmUp = getNumber(settings, "plugin_warmup_blocks", 0.0);
        if (warmUp >= 0.0 && warmUp <= 64.0)
            o.warmUpBlocks = static_cast<int>(warmUp);
        o.scan.workDir = paths.temp;
        o.scan.probeExe = base::os::executablePath(); // Main.cpp answers the probe flag
        o.scan.abi.unit = unit;
        // <shared>/Plugins first (named after no app: on the unit the stick's root under the boot menu, else
        // /root/data; the desktop's data folder), then the other storage's (a stick's when DriftOS runs from the internal
        // storage, and the other way round), then the CLAP paths. A plug-in in both is the first one's. On the stick the boot menu files DriftOS's own plug-ins there.
        if (! shared.empty())
        {
            const auto folder = shared / "Plugins";
            std::error_code ec;
            std::filesystem::create_directories(folder, ec);
            std::vector<std::string> folders {folder.string()};
            if (unit)
                for (auto& onStick : stickPluginFolders(platform.storage()))
                    folders.push_back(std::move(onStick));
            o.installFolder = pluginInstallFolder(platform.storage(), folder.string(), folders);
            if (unit)
                if (auto inside = internalPluginFolder(platform.storage()); ! inside.empty())
                    folders.push_back(std::move(inside));
            o.searchPaths.insert(o.searchPaths.begin(), folders.begin(), folders.end());
            o.lv2Paths.insert(o.lv2Paths.begin(), folders.begin(), folders.end());
            o.scan.documentationFolder = shared / "PluginDocs";
            o.presetsFolder = presetsRoot(shared, savePlace, "Plugins");
        }
        o.autosaveCopy = [&document] { return document ? document->autosaveCopy() : std::filesystem::path{}; };
        if (! settingsFile.empty())
            o.scan.cacheFile = (settingsFile.parent_path() / "plugin-scan.cache").string();
        if (document) // the states the session writes, beside the document's autosave and resume state
            o.sessionFolder = document->pluginSessionDir().string();
        plugins = std::make_unique<PluginHost>(
            clapLibraries, engine->bridge(), engine->engine().sampleRate(), bus,
            [&document] { return document ? document->bundle() : std::filesystem::path {}; }, std::move(o));
        if (unit && ! shared.empty())
            plugins->findInstallFolder = [&platform, &host = *plugins, own = (shared / "Plugins").string()] {
                return pluginInstallFolder(platform.storage(), own, host.searchPaths());
            };
        if (get(settings, "plugin_scan", unit ? "boot" : "lazy") == "boot")
            plugins->scanAtBoot();
    }

    startLog.step("plug-ins");
    const auto droppedBeforeProject = engine->bridge().dropped();
    // Start the project's early-exit watch after discovery. Slow probes must not consume its recovery window.
    if (document)
    {
        const auto nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
        for (const auto& line : document->start(nowMs))
            APP_LOG_INFO("doc", "%s", line.c_str());
        if (plugins) // a user SAVE writes the live plug-in states first, then the bundle gets the ones it names
            plugins->attach(*document);
    }
    if (engine->sync().stats().scenes == 0) // start() opened nothing through the bus: install the project as it is
        engine->sync().installProject(bus.project());
    startLog.step("project");

    if (audio)
    {
        const bool timing = internalCodecs && get(settings, "audio_diagnostics", "0") == "1";
        plugin::clap::Instance::setProcessTiming(timing); // before the first frame mounts any plug-ins
        const char* renderMode = "test tone";
        if (toneHz <= 0)
        {
            renderMode = "engine, helper off";
            engine->engine().setDspTiming(timing);
            const bool helperPinned = map[base::threads::Role::Dsp].cores != 0;
            if (getNumber(settings, "dsp_threads", unit && helperPinned ? 1.0 : 0.0) >= 1.0)
            {
                const bool adaptiveCompatible = sp16Codecs && ! converter;
                const bool adaptive = get(settings, "dsp_adaptive", adaptiveCompatible ? "1" : "0") == "1";
                if (engine->startDspHelper(map, adaptive && adaptiveCompatible, timing))
                {
                    renderMode = "engine, helper started";
                    if (adaptive && ! adaptiveCompatible)
                        APP_LOG_INFO("dsp", "adaptive scheduling unavailable for this audio device; using the alternating split");
                }
                else
                {
                    renderMode = "engine, helper unavailable";
                    APP_LOG_WARN("dsp", "track render helper unavailable; rendering on one core");
                }
            }
        }
        if (toneHz <= 0 && (unit || networkOverride))
        {
            ethernet = std::make_unique<driftnet::Route>(format.periodFrames, map, get(settings, "driftnet_interface"),
                                                       get(settings, "driftnet_tai_offset"), unit);
            ethernet->frame(utility, networkOverride);
            engine->engine().setTrackTap(&ethernet->tap);
        }
        hal::AudioCallback& callback = toneHz > 0   ? static_cast<hal::AudioCallback&>(tone)
                                       : converter ? static_cast<hal::AudioCallback&>(*converter)
                                                   : *engine;
        if (auto started = audio->start(callback))
        {
            APP_LOG_INFO("audio", "%s: %.0f Hz, %d frames x %d, in %d out %d", audio->info().name.c_str(),
                         format.rate, format.periodFrames, format.periods, format.inputChannels, format.outputChannels);
            if (timing)
                APP_LOG_INFO("audio", "diagnostic render: %s", renderMode);
            // The frames from a rendered frame to the speaker: the playhead and a pad hit's recorded step use it.
            const auto queueFrames = audio->stats().outputLatencyFrames;
            engine->setOutputLatency(converter && toneHz <= 0 ? converter->engineOutputLatency(queueFrames)
                                                              : static_cast<int>(queueFrames));
        }
        else
        {
            APP_LOG_ERROR("audio", "%s: %s (%s)", request.id.c_str(), started.error().message.c_str(),
                          started.error().detail.c_str());
            audio.reset();
            engine->engine().setTrackTap(nullptr);
            ethernet.reset();
            engine->stopDspHelper();
        }
    }

    startLog.step("audio start");
    crashContext = "running";
    LoopOptions loopOptions;
    loopOptions.runSeconds = getNumber(settings, "run_seconds", 0.0);
    loopOptions.backend = get(settings, "render", unit ? "gles2" : "soft") == "gles2"
                              ? hal::RenderBackend::Gles2
                              : hal::RenderBackend::Soft;
    // Let the launcher's transition own the screen until the first GUI frame when it requests a receipt.
    loopOptions.showStartupFrame = unit && ! firstFrame.wanted();
    Loop loop(platform, loopOptions, &termination);
    startLog.step("screen");

    utility.attachProject(&bus);
    UtilitySync utilitySync(engine->bridge(), utility, &bus); // the strip's USER sets, metronome volume, …
    // The external audio interface as a secondary of the master device (only with a master).
    std::unique_ptr<ExtAudioHost> extAudio;
    if (audio)
    {
        audio::MasterInfo master;
        master.rate = format.rate;
        master.period = format.periodFrames;
        if (converter) // the bridges run inside the engine's callback: the engine's rate, ~ the period in its frames
        {
            master.rate = base::kEngineRate;
            master.period = static_cast<int>(std::lround(format.periodFrames * base::kEngineRate / format.rate));
        }
        extAudio = std::make_unique<ExtAudioHost>(platform.audio(), *engine, utility, &bus, master, audio->info().id);
        extAudio->describeMaster({audio->info().id, audio->info().name, format, audio->analogLoop() != nullptr});
    }
    startLog.step("interfaces");
    // MIDI ports and PRO DJ LINK (midi=0: none).
    std::unique_ptr<MidiHost> midi;
    if (get(settings, "midi", "1") != "0")
        midi = std::make_unique<MidiHost>(platform.midi(), *engine, map, utility, &bus, platform.network(),
                                           platform.inputWake(), unit);
    // The MIDI controllers (ports whose ROLE is CONTROLLER drive the logical controls).
    ControllerHost controllers(midi.get(), utility);
    // KEYBOARD MAP: the user's key bindings live in the preferences.
    auto* keys = platform.keyBindings();
    if (keys != nullptr)
        keys->restore(utility.text("keyboard.map"));
    std::uint64_t keysSaved = keys != nullptr ? keys->revision() : 0;

    // The songs of the DECK tracks. A plug-in that still holds the track's place in the engine leaves it first.
    auto decks = std::make_unique<DeckHost>(
        bus, engine->bridge(), samples.workers(), map, [&samples] { return samples.tracks().roots(); },
        [p = plugins.get()](int scene, int track) { return p != nullptr && p->tracks().mounted(scene, track); },
        std::filesystem::path(paths.data) / "System" / "Songs", &samples.scheduler());

    // A track exchange moves the two tracks' plug-ins and decks with them (the engine moves their instruments in the
    // same block).
    const int instrumentExchange =
        engine->sync().addExchangeHook([p = plugins.get(), d = decks.get()](int scene, int a, int b) {
            if (p != nullptr)
                p->exchange(scene, a, b);
            d->exchange(scene, a, b);
        });

    startLog.step("MIDI");
    // The GUI (gui=0: none, the loop's plain frame).
    StripLive strip; // the strip's live contact, for TOUCH STRIP SETTING
    // SCREEN SAVER / AUTO STANDBY / LCD BRIGHTNESS (declared before the GUI, which calls it).
    PowerHost power(&platform, &utility, static_cast<double>(base::os::monotonicNs()) / 1e6);
    power.setStandbyHook([&standby] { standby.request(); });
    power.setSources({
        [&midi] { return midi && midi->wanted().pdjl; },
        [&platform, &extAudio, &bootStick]
        {
            if (! bootStick.empty())
                return true; // the launcher may mount the stick outside the browser's removable volumes
            for (const auto& v : platform.storage().volumes())
                if (v.removable)
                    return true;
            if (extAudio)
                for (const auto& c : extAudio->choices())
                    if (c.connected)
                        return true;
            return false;
        },
        {}, // USB MASS STORAGE MODE: not on these platforms yet
    });
    bool exitToBootmenu = false;
    AnalogFilterCv filterCv;
    auto* filterBoard = audio ? audio->analogLoop() : nullptr;
    const bool hasCvWriter = filterBoard && filterCv.start(map, engine->engine(), *filterBoard);
    WebDisplay web(map, unit ? "eth0" : get(settings, "network_interface"));
    std::unique_ptr<GuiHost> gui;
    std::optional<ProjectAudioReady> bootAudio;
    int updates = 0; // passes of the loop, up to 2
    loop.setFirstFrameHook([&] {
        if (firstFrame.send() && gui)
            gui->filmPresented(static_cast<double>(base::os::monotonicNs()) / 1e6);
        startLog.picture();
        if (updates >= 2) // the interfaces were attached while the launcher still covered the screen
            APP_LOG_INFO("start", "%s", startLog.text().c_str());
        if (bootAudio)
        {
            gui->context().performer->endProjectOpen(! gui->shell().popupOpen());
            bootAudio.reset();
        }
    });
    if (get(settings, "gui", "1") != "0")
    {
        const auto atlas = atlasDirectory(settings);
        AppContext context;
        context.synthPresetFile = packagedFile(paths.data, unit ? bootStick : "", "MIDI/presets.tsv");
        if (context.synthPresetFile.empty())
            context.synthPresetFile = std::filesystem::path(atlas).parent_path() / "midi-guide" / "presets.tsv";
        context.bootFilm = ! filmFile.empty();
        context.samples = &samples;
        context.waveTables = &waveTables;
        context.document = document.get();
        context.platform = &platform;
        context.settings = &utility;
        context.audioOverrides = std::move(audioOverrides);
        context.driftnetStatus = [&ethernet] { return ethernet ? ethernet->status() : std::string("NO ENGINE"); };
        context.midi = midi.get();
        context.extAudio = extAudio.get();
        context.controllers = &controllers;
        context.keys = keys;
        context.strip = &strip;
        context.power = &power;
        context.webDisplay = &web;
        context.plugins = plugins.get();
        context.decks = decks.get();
        context.fxPresetsFolder = presetsRoot(shared, savePlace, "FX");
        context.analogLoop = filterBoard;
        context.analogCv = hasCvWriter ? &filterCv : nullptr;
        if (unit && ! bootStick.empty())
            context.exitToBootmenu = [&exitToBootmenu] { exitToBootmenu = true; };
        artwork.join();
        context.atlas = &readyAtlas;
        gui = std::make_unique<GuiHost>(bus, engine.get(), atlas, settingsFile, context);
        gui->playFilm(std::move(film));
        // An untitled autosave is dirty on resume. A new project (including recovery to a blank)
        // has no audio to wait for. A started device can still be on block zero here.
        if ((unit || firstFrame.wanted()) && document && (! document->untitled() || bus.dirty()) &&
            audio && audio->info().id != "offline" && toneHz <= 0 && platform.display())
        {
            bootAudio.emplace(droppedBeforeProject);
            gui->context().performer->beginProjectOpen();
        }
        const auto caution = [&gui](const char* title, std::vector<std::string> lines) {
            gui::MessageRequest notice;
            notice.icon = gui::glyph::Kind::Caution;
            notice.title = title;
            notice.lines = std::move(lines);
            notice.buttons = {{"OK", gui::ButtonStyle::Primary}};
            gui->shell().showMessage(std::move(notice));
        };
        auto warning = document ? document->recoveryWarning() : std::string {};
        if (document && warning.empty())
            warning = document->startNotice();
        if (! warning.empty())
            caution("PROJECT RECOVERY", {std::move(warning)});
        if (document && document->diskNeedsCheck())
            caution("CHECK THE DRIVE", {Document::kCheckDisk});
        gui->setFrameDiagnostics(get(settings, "audio_diagnostics", "0") == "1"); // the "gui" lines at quit
        const auto now = [] { return static_cast<double>(base::os::monotonicNs()) / 1e6; };
        if (extAudio)
            extAudio->setNotice(
                [&gui](const std::string& text)
                {
                    if (gui) // it goes first at quit
                        gui->shell().showToast(text);
                });
        if (plugins) // why an edit's instrument check refused it, or what it did not restore, from any view or key
            plugins->setNotice(
                [&gui](const std::string& text)
                {
                    if (gui)
                        gui->shell().showToast(text);
                });
        loop.setTouchHook([&gui, &web, now](const hal::TouchEvent& t) {
            web.localTouch(*gui, t);
            gui->touch(t, now());
        });
        loop.setDrawHook([&, now](hal::RenderSurface& s) {
            // Leave the launcher's VHS (or its last picture) in place. The frame hook keeps
            // delivering completions and servicing POWER. Only a real draw sends the receipt.
            if (bootAudio)
            {
                if (standby.ready() || standby.alone())
                    return false;
                auto& ctx = gui->context();
                ctx.engine->collect(); // normally done in GuiHost::frame, including FX requests
                const auto state = audio->lost() ? ProjectAudioReady::State::Incomplete : bootAudio->poll(now(), ctx);
                if (state == ProjectAudioReady::State::Waiting)
                    return false;
                if (state == ProjectAudioReady::State::Incomplete)
                {
                    ctx.performer->endProjectOpen(false);
                    bootAudio.reset();
                    gui->shell().showToast(ProjectAudioReady::kWarning);
                }
                startLog.step("project audio");
            }
            web.pump(*gui);
            if (audio && web.watching())
            {
                const auto stats = audio->stats(); // snapshot only: leave the DSP meter's averaging window intact
                web.observeAudio(stats.load, stats.xruns, ethernet ? ethernet->tap.dropped() : 0);
            }
            gui->shell().setRefresh(static_cast<double>(loop.refreshNs()) / 1e6);
            const bool drew = gui->frame(s, now());
            if (! drew)
                web.capture(*gui); // a browser can join while the local screen is idle
            return drew;
        });
        loop.setIdlePredicate([&gui] { return gui->canIdle(); });
        // Keep SEARCH moves in one batch per frame. A second seek can make the streamer refill twice.
        loop.setEarlyStripPredicate([&decks] { return ! decks->stripSearchActive(); });
        gui->shell().setDspLoadSource(
            [&audio]
            {
                gui::Shell::DspLoad d;
                if (audio)
                {
                    d.load = audio->takeLoad();
                    d.xruns = audio->stats().xruns;
                }
                return d;
            });
    }

    // Every control event from the loop (panel, keyboard map, the board's strip). The unit's POWER key (a platform with
    // a standby) asks for the standby, which the frame hook runs. Elsewhere Control::Power goes to the GUI like any key
    // (nothing binds it).
    const bool powerKey = platform.caps().standby;
    loop.setControlHook(
        [&gui, &strip, &standby, powerKey](const hal::ControlEvent& e)
        {
            if (powerKey && e.control == hal::Control::Power && e.kind == hal::ControlEvent::Kind::Press)
            {
                APP_LOG_INFO("app", "POWER key: saving, then standby");
                standby.request(true);
                return;
            }
            strip.observe(e);
            if (gui)
                gui->control(e, static_cast<double>(base::os::monotonicNs()) / 1e6);
        });
    if (auto* s = platform.strip())
        if (auto r = s->start(); ! r)
            APP_LOG_WARN("input", "touch strip: %s", r.error().message.c_str());

    DevConsole console;
    console.add("quit", "quit the program", [&](std::string_view) {
        loop.quit();
        return std::string("bye\n");
    });
    console.add("audio", "the audio device and its counters", [&](std::string_view) {
        if (! audio)
            return std::string("no audio device\n");
        const auto s = audio->stats();
        char text[256];
        std::snprintf(text, sizeof text, "%s: %.0f Hz, %d x %d, periods %llu, xruns %llu, load %.1f %%%s\n",
                      audio->info().id.c_str(), audio->format().rate, audio->format().periodFrames,
                      audio->format().periods, static_cast<unsigned long long>(s.periods),
                      static_cast<unsigned long long>(s.xruns), static_cast<double>(s.load) * 100.0, audio->lost() ? " (lost)" : "");
        return std::string(text);
    });
    console.add("devices", "list the audio devices", [&](std::string_view) {
        std::string out;
        for (const auto& d : platform.audio().list())
            out += d.id + "  " + d.name + "\n";
        return out;
    });
    console.add("midi", "the MIDI ports", [&](std::string_view) {
        return midi ? midi->describe() : describeMidi(platform);
    });
    console.add("doc", "the open project", [&](std::string_view) {
        return document ? document->describe() : std::string("no document\n");
    });
    console.add("save", "save the project", [&](std::string_view) {
        if (! document)
            return std::string("no document\n");
        const auto r = document->save();
        return r ? "saved " + document->bundle().string() + "\n" : r.error().message + "\n";
    });
    console.add("engine", "the engine's sync counters", [&](std::string_view) {
        const auto st = engine->sync().stats();
        const auto f = engine->feed();
        char text[256];
        std::snprintf(text, sizeof text,
                      "blocks %llu, %s, %.2f bpm, scene %d pattern %d; sent params %llu scenes %llu patterns %llu "
                      "failed %llu\n",
                      static_cast<unsigned long long>(f.blocks), f.playing ? "playing" : "stopped",
                      static_cast<double>(f.bpm), f.scene + 1, f.pattern + 1,
                      static_cast<unsigned long long>(st.params), static_cast<unsigned long long>(st.scenes),
                      static_cast<unsigned long long>(st.patterns), static_cast<unsigned long long>(st.failed));
        return std::string(text);
    });
    console.add("samples", "the samples in memory and those that play from the drive", [&](std::string_view) {
        const auto& s = samples.streamer();
        char text[200];
        std::snprintf(text, sizeof text,
                      "loaded %.1f MB; from the drive: files of %.1f MB open (%.1f MB at most), %.1f MB read ahead, "
                      "%llu chunks too late\n",
                      static_cast<double>(samples.pool().residentBytes()) / 1e6,
                      static_cast<double>(base::os::PagedFile::openBytes()) / 1e6, static_cast<double>(s.mostOpen()) / 1e6,
                      static_cast<double>(s.heldBytes()) / 1e6,
                      static_cast<unsigned long long>(s.lateChunks()));
        return std::string(text);
    });
    console.add("shot", "shot <file.ppm>: write the last GUI frame", [&](std::string_view file) {
        if (! gui)
            return std::string("no GUI\n");
        return gui->writeScreenshot(std::string(file)) ? std::string("ok\n") : std::string("failed\n");
    });
    console.add("threads", "the thread map in use", [&](std::string_view) { return map.describe() + "\n"; });
    console.add("log", "log <debug|info|warn|error>: set the log level", [&](std::string_view level) {
        log.setLevel(levelFrom(std::string(level)));
        return std::string("ok\n");
    });
    const bool consoleOn = get(settings, "console") == "1";
    if (consoleOn)
        if (auto r = console.start(map); ! r)
            APP_LOG_WARN("console", "%s", r.error().message.c_str());
    // Everything a standby writes, each write checked: the plug-in states (as a SAVE writes them: PluginHost::saveFor
    // into the session store, with the knob turns still queued for the audio thread, their ids into the project), the
    // unsaved changes and the resume state (Document::prepareStandby), the preferences. One that fails does not stop
    // the others; the first failure is returned.
    const auto saveForHandoff = [&](bool powerOff) -> base::Result<void>
    {
        base::Result<void> result;
        const auto keep = [&result](base::Result<void> r)
        {
            if (! r)
                APP_LOG_ERROR("app", "%s (%s)", r.error().message.c_str(), r.error().detail.c_str());
            if (result)
                result = std::move(r);
        };
        if (document)
            document->waitForSave(true); // a SAVE in flight first (its result, then the standby's own writes)
        if (plugins)
            if (auto r = plugins->saveFor(document ? document->bundle() : std::filesystem::path {}); ! r)
            {
                const auto& e = r.error();
                keep(base::Result<void>::failure("Could not write the plug-in states",
                                                 e.detail.empty() ? e.message : e.message + ": " + e.detail));
            }
        if (document)
            keep(document->prepareStandby(powerOff));
        if (! utility.save())
            keep(base::Result<void>::failure("Could not write the preferences", settingsFile.string()));
        return result;
    };
    ThermalWatch thermal;
    bool idleInhibited = false; // the screensaver is held off while the transport runs (plan §13.2 Power)
    std::uint64_t savesEnded = 0;
    loop.setFrameHook(
        [&]
        {
            const bool playing = engine->playing();
            if (playing != idleInhibited)
            {
                idleInhibited = playing;
                platform.power().inhibitIdle(playing);
            }
            if (consoleOn)
                console.poll();
            if (document)
                document->frame(static_cast<double>(base::os::monotonicNs()) / 1e6, playing);
            if (document && std::exchange(savesEnded, document->savesEnded()) != document->savesEnded())
            {
                auto roots = samples.tracks().roots();
                roots.bundle = document->bundle();
                samples.tracks().setRoots(std::move(roots));
                // On a FAT disk the project's files were away for a moment.
                samples.tracks().retryBundleLoads(bus.project(), base::kEngineRate);
                decks->retry();
            }
            const double nowMs = static_cast<double>(base::os::monotonicNs()) / 1e6;
            if (unit && gui)
                if (const auto notice = thermal.poll(nowMs, [&] { return platform.sensors().socTemperatureC(); }))
                    gui->shell().showToast(*notice);
            auto* panel = platform.panel();
            const bool powerSwitch = powerKey && panel && panel->caps().powerSwitch;
            const auto powerOn = [&] { return powerSwitch && ! panel->powerHeld(); };
            if (powerSwitch && panel->powerHeld() && ! standby.requested())
            {
                // Its key event can still be on the way, or lost when the queue overflows behind a long frame.
                APP_LOG_INFO("app", "POWER key: saving, then standby");
                standby.request(true);
            }
            if (standby.requested() && gui)
                gui->endFilm(nowMs); // its threads leave the processors and the stick to the save
            const bool busy = document && (document->saving() || document->fileEditInProgress());
            const bool waited = standby.waiting();
            std::uint64_t activity = 0;
            if (busy && standby.requested())
            {
                if (standby.byPower())
                    document->finishSoon();
                const auto traffic = base::os::diskTraffic();
                activity = traffic.read + traffic.written;
            }
            const auto asked = standby.takeRequest(busy, powerOn(), activity, nowMs);
            if (standby.waiting())
            {
                base::os::extendExitOnCrash();
                if (! waited)
                    APP_LOG_INFO("app", "standby: waiting for the running save or file operation");
            }
            // A later input in the same batch can arm a take after the exit was accepted.
            const bool menuRequested = std::exchange(exitToBootmenu, false) && gui && gui->allowBootmenuExit();
            if (asked != StandbyHandoff::Request::None)
            {
                const bool byKey = asked == StandbyHandoff::Request::Power;
                if (byKey)
                    base::os::exitOnCrash(StandbyHandoff::kExitCode, kPowerLimit, standby.receipt());
                const auto r = standby.prepare(
                    [&]
                    {
                        auto saved = saveForHandoff(byKey);
                        if (! byKey)
                            return saved;
                        return powerOn() ? base::Result<void>::failure("POWER is on again") : base::Result<void> {};
                    },
                    byKey);
                if (r && standby.alone()) // as the unit's own software does it: everything written out, then the switch
                {
                    platform.storage().syncAll();
                    log.sync();
                    if (byKey && powerOn())
                        standby.stayOn();
                }
                if (r && (standby.ready() || standby.alone()))
                {
                    if (standby.alone())
                    {
                        if (auto* display = platform.display())
                            display->keepPicture();
                        if (! panel || ! panel->switchOff())
                            APP_LOG_ERROR("app", "standby: no panel link to ask");
                    }
                    loop.quit();
                    return;
                }
                APP_LOG_WARN("app", "staying on: %s", r ? "POWER is on again" : r.error().message.c_str());
                base::os::cancelExitOnCrash();
                power.woke(nowMs); // AUTO STANDBY's four hours start again
            }
            else if (menuRequested)
            {
                if (const auto r = saveForHandoff(false); r)
                {
                    platform.storage().syncAll();
                    loop.quit();
                    return;
                }
                else if (gui)
                {
                    // the save can have taken seconds: what is shown now opens now
                    gui->shell().setNow(static_cast<double>(base::os::monotonicNs()) / 1e6);
                    gui->shell().showToast(r.error().message);
                }
            }
            // Controller ports first: their taps follow into this frame's MIDI settings.
            controllers.frame([&gui, &strip, nowMs](const hal::ControlEvent& e) {
                strip.observe(e);
                if (gui)
                    gui->control(e, nowMs);
            });
            if (keys != nullptr && keys->revision() != keysSaved)
            {
                keysSaved = keys->revision();
                utility.setText("keyboard.map", keys->save());
            }
            // Leave the sound cards alone on the first pass. On resume their discovery then
            // overlaps project setup. A blank project can already show its first picture.
            const int pass = std::exchange(updates, std::min(updates + 1, 2));
            if (pass == 0)
                startLog.step("pages");
            if (midi && pass != 0)
                midi->frame(nowMs);
            if (pass == 1)
                startLog.step("MIDI ports");
            if (extAudio && pass != 0)
                extAudio->frame(nowMs);
            if (pass == 1)
            {
                startLog.step("audio interfaces");
                if (! bootAudio)
                    APP_LOG_INFO("start", "%s", startLog.text().c_str());
            }
            if (machineRevision != utility.revision())
            {
                syncMachineSettings();
                syncAutosave();
                samples.followPlace();
                machineRevision = utility.revision();
            }
            stretchBank.collect();
            utilitySync.frame();
            if (ethernet && ! networkOverride)
                ethernet->frame(utility, networkOverride);
            const auto feed = engine->feed();
            decks->follow(feed.scene, feed.pendingScene);
            if (plugins)
                plugins->frame(static_cast<std::uint32_t>(static_cast<std::uint64_t>(nowMs)), feed.scene,
                               feed.pendingScene);
            decks->install();
            if (! gui)
                engine->collect(); // the GUI's frame collects otherwise
            if (nowMs - volumesAtMs >= 2000.0)
            {
                volumesAtMs = nowMs;
                if (samples.setVolumes(volumeLocations(), &bus.project()))
                    decks->retry();
                samples.followPlace();
                if (plugins)
                    plugins->followInstallFolder();
            }
            if (audio)
            {
                const auto stats = audio->stats();
                samples.scheduler().observeAudioStats(stats.load, stats.xruns);
            }
            samples.frame();
            samples.followStarts(bus.project(), bus.generation(), feed.scene, feed.pendingScene);
            waveTables.frame(bus);
            if (pass == 0)
                startLog.step("first update");
        });

    const auto result = loop.run();
    // The launcher switches the unit off on the receipt and exit status 76 (a signal since then: a plain quit).
    const bool handedOff = standby.ready() && result.signal == 0;
    const bool powerOff = handedOff || standby.alone();
    if (handedOff && ! standby.preservePanel())
        platform.power().muteOutputs(true); // older launchers use a fixed, muted standby frame
    if (const auto shot = get(settings, "screenshot"); gui && ! shot.empty())
    {
        if (gui->writeScreenshot(shot))
            APP_LOG_INFO("gui", "screenshot %s", shot.c_str());
        else
            APP_LOG_WARN("gui", "screenshot %s: no frame or not writable", shot.c_str());
    }
    console.stop();
    crashContext = "shut-down";
    if (document)
    {
        document->finishSoon();
        document->waitForSave(true); // a SAVE in flight first (the GUI is still there for its completion)
    }
    if (plugins && ! powerOff)
        plugins->save(true); // the changed plug-in states (knob turns still queued too), recorded before the autosave
    if (document)
    {
        if (! powerOff)
            document->shutdown();
        if (plugins)
            plugins->detach(*document); // the plug-in host goes before the document
    }

    if (auto* s = platform.strip())
        s->stop();
    if (idleInhibited)
        platform.power().inhibitIdle(false);
    if (auto* panel = platform.panel(); panel && ! standby.alone()) // alone: its last frame switches the unit off
    {
        if (handedOff && standby.keepTimer() && standby.handOver(panel->releaseForStandby()))
            APP_LOG_INFO("app", "standby: leaving the panel link running for the launcher");
        else
            panel->stop();
    }
    // Everything is written, and the launcher has what it needs. A crash or a hang in what is left must not leave the
    // unit on.
    if (handedOff)
    {
        if (auto* display = platform.display())
            display->keepPicture();
        base::os::exitOnCrash(StandbyHandoff::kExitCode, kPowerCloseLimit);
    }
    if (audio)
    {
        audio->stop();
        const auto s = audio->stats();
        APP_LOG_INFO("audio", "stopped after %llu periods, %llu xruns", static_cast<unsigned long long>(s.periods),
                     static_cast<unsigned long long>(s.xruns));
    }
    filterCv.stop();
    audio.reset(); // the device is closed before the engine it called goes
    engine->stopDspHelper();
    engine->engine().setTrackTap(nullptr);
    ethernet.reset();
    engine->reportDspTiming();
    if (gui)
        gui->reportFrameStats();
    gui.reset();      // first: the page on screen sends its last commands, which reach the hosts below
    extAudio.reset(); // the master is stopped: the bridges can go, then the secondaries close
    engine->sync().removeExchangeHook(instrumentExchange);
    decks.reset();
    plugins.reset();  // nothing renders them now
    converter.reset();
    midi.reset(); // the port threads end before the engine's MIDI hub goes
    if (document)
        document->setSamples({}); // `samples` goes before the document
    samples.detach();
    if (document)
        document->bus().setApplyHook({});
    else
        scratchBus->setApplyHook({});
    engine.reset();
    const char* why = result.signal != 0    ? "signal"
                      : result.windowClosed ? "window closed"
                      : powerOff            ? "standby"
                                            : "done";
    APP_LOG_INFO("app", "quit (%s) after %llu frames", why, static_cast<unsigned long long>(result.frames));
    platform.tuning().restore();
    log.drainRealtime();
    log.sync();
    if (standby.alone()) // the power goes any moment: nobody else draws or answers until then
        base::os::sleepForNs(std::int64_t {kPowerCutSeconds} * 1'000'000'000);
    return handedOff ? StandbyHandoff::kExitCode : 0;
}
} // namespace app
