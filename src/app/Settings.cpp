#include "app/Settings.h"

#include "base/os/File.h"
#include "base/os/Process.h"

#include <cmath>
#include <iterator>

namespace app
{
namespace
{
std::string_view trim(std::string_view s) noexcept
{
    while (! s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (! s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r'))
        s.remove_suffix(1);
    return s;
}
} // namespace

base::Result<hal::PlatformSettings> parseCommandLine(std::span<const char* const> args)
{
    hal::PlatformSettings s;
    for (const char* a : args)
    {
        std::string_view arg(a);
        if (arg == "--help" || arg == "-h")
        {
            s["help"] = "1";
            continue;
        }
        if (arg.starts_with("--"))
            arg.remove_prefix(2);
        const auto eq = arg.find('=');
        if (eq == std::string_view::npos || eq == 0)
        {
            if (! arg.empty() && a[0] == '-')
            {
                s[std::string(arg)] = "1"; // --flag
                continue;
            }
            return base::Result<hal::PlatformSettings>::failure("Bad argument", std::string(a));
        }
        s[std::string(arg.substr(0, eq))] = std::string(arg.substr(eq + 1));
    }
    return s;
}

void mergeConfigText(std::string_view text, hal::PlatformSettings& out)
{
    while (! text.empty())
    {
        const auto nl = text.find('\n');
        auto line = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view {} : text.substr(nl + 1);
        if (const auto hash = line.find('#'); hash != std::string_view::npos)
            line = line.substr(0, hash);
        const auto eq = line.find('=');
        if (eq == std::string_view::npos)
            continue;
        const auto key = trim(line.substr(0, eq));
        if (key.empty())
            continue;
        out.emplace(std::string(key), std::string(trim(line.substr(eq + 1))));
    }
}

std::string environmentPrefix(std::string_view appId)
{
    std::string out;
    for (const char c : appId)
    {
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        out += c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : alnum ? c : '_';
    }
    return out + '_';
}

void mergeEnvironment(std::span<const std::pair<std::string, std::string>> vars, std::string_view prefix,
                      hal::PlatformSettings& out)
{
    for (const auto& [name, value] : vars)
    {
        if (name.size() <= prefix.size() || ! name.starts_with(prefix))
            continue;
        std::string key = name.substr(prefix.size());
        for (char& c : key)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
        out.emplace(std::move(key), value);
    }
}

void mergeSettingsEnvironment(hal::PlatformSettings& out)
{
    constexpr std::string_view currentPrefix = "DRIFTOS_";
    constexpr std::string_view previousPrefix = "HDSLAVEOS_SP16_";
    if (const auto id = base::os::environment("BOOTMENU_APP_ID"); id && ! id->empty())
    {
        const auto prefix = environmentPrefix(*id);
        if (prefix != currentPrefix && prefix != previousPrefix)
            mergeEnvironment(base::os::environmentWithPrefix(prefix), prefix, out);
    }
    mergeEnvironment(base::os::environmentWithPrefix(currentPrefix), currentPrefix, out);
    mergeEnvironment(base::os::environmentWithPrefix(previousPrefix), previousPrefix, out);
}

base::Result<void> mergeConfigFile(const std::string& path, hal::PlatformSettings& settings)
{
    auto text = base::os::readFile(path, 1 << 20);
    if (! text)
        return text.error();
    const auto& bytes = text.value();
    mergeConfigText(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), settings);
    return {};
}

CodecBuffer codecBuffer(float setting) noexcept
{
    const auto i = std::lround(setting);
    return i >= 0 && i < std::ssize(kCodecBuffers) ? kCodecBuffers[i] : kCodecBuffers[0];
}

bool previewBootFilm(const hal::PlatformSettings& settings, bool unit)
{
    const auto film = settings.find("boot_film"), gui = settings.find("gui");
    return film != settings.end() && film->second == (unit ? "preview" : "1") &&
           (gui == settings.end() || gui->second != "0");
}

const char* usage() noexcept
{
    return "usage: driftos [--config=<file>] [--<key>=<value>] ...\n"
           "  or DRIFTOS_<KEY>=<value> in the environment. The command line takes precedence,\n"
           "  then the environment, then the config file.\n"
           "\n"
           "  audio_device=<id>     null | offline | file:<out.wav> | jack | a device id from --list_audio\n"
           "  audio_rate=<hz>       44100 (default)\n"
           "  unit=sp16|djs1000     override the boot menu unit on the i.MX6 build\n"
           "  audio_period=<frames> 64 for SP-16 internal audio, 256 elsewhere by default\n"
           "  audio_periods=<n>      2 for SP-16 internal audio, 3 elsewhere by default\n"
           "  audio_filter_return_headroom=0|1 request at least four FILTER RETURN capture periods (default 1)\n"
           "  audio_aux_headroom=0|1 reserve a writable period on PHONES and FILTER SEND (default 1)\n"
           "  audio_filter_loop_rest=0|1 no transfers on FILTER SEND and RETURN while the filter is off (default 0)\n"
           "  dsp_threads=0|1        track render helper (SP-16 with a pinned DSP role defaults to 1)\n"
           "  dsp_adaptive=0|1      cost-based track scheduling on SP-16 internal audio (default 1 there)\n"
           "  afs_loop_latency_frames=<frames>  analog loop delay before the engine input block (optional)\n"
           "  dither=0|1            SP-16 internal playback dither (default 0)\n"
           "  as1_scene_program=changed|hold|always  AS-1 bank/program recall on scene changes (default changed)\n"
           "  audio_diagnostics=0|1  log SP-16 period, queue and DSP timings at exit (default 0)\n"
           "  audio_pcm_trace=<dir>  export a short SP-16 route recording to an existing directory at exit\n"
           "  audio_inputs=<n>      input channels to open (-1 = all; default: all on the unit, 0 on a desktop)\n"
           "  driftnet=auto|off|<IPv4>   16 tracks over Ethernet to DriftNet, UDP 5004 and up (unit default auto)\n"
           "  driftnet_interface=<name>  local IPv4 interface for the stream (optional)\n"
           "  driftnet_tai_offset=<s>    TAI minus UTC, only with external PTP clock discipline\n"
           "  test_tone=<hz>        play a sine on MAIN instead of the engine (diagnostics)\n"
           "  run_seconds=<s>       quit after s seconds (smoke tests)\n"
           "  list_audio=1          print the audio devices and quit\n"
           "  list_midi=1           print the MIDI ports and quit\n"
           "  midi=0                no MIDI ports and no PRO DJ LINK\n"
           "  plugins=0             no CLAP or LV2 plug-ins (PLUGIN tracks stay silent)\n"
           "  plugin_scan=boot|lazy  scan before audio starts (unit default) or on first use (desktop default)\n"
           "  plugin_load_pacing=1  load CLAP files in the background (default 0)\n"
           "  plugin_load_rate=<KiB/s>  read pace of a plug-in file (default 8192; 0 = unpaced)\n"
           "  plugin_load_max_ms=<ms>   longest paced read of one plug-in file (default 2000)\n"
           "  plugin_warmup_blocks=<n>  silent blocks a CLAP instance runs before playback (default 0)\n"
           "  console=1             developer console on standard input (type help)\n"
           "  render=soft|gles2     the renderer (default gles2 on SP-16, soft elsewhere)\n"
           "  ui_idle=0|1          slow the native SP-16 UI when idle, with panel wake-up (default 1)\n"
           "  boot_film=1           desktop film preview from source resources (800 x 480)\n"
           "  boot_film=preview     SP-16 test only, requires a separately supplied film\n"
           "  gui=0                 no GUI (a plain frame; the engine and the document still run)\n"
           "  screenshot=<file>     write the last GUI frame (PPM) at quit\n"
           "  resources=<dir>       where atlas/ is (default: next to or above the program)\n"
           "  realtime=off          no real-time scheduling\n"
           "  thread_map=<spec>     override thread placement (role:cores@prio,...)\n"
           "  log_level=debug|info|warn|error\n"
           "  resume=0              start with a new project instead of the last one\n"
           "  autosave=0            no timed autosave copies (System/autosave), whatever UTILITY's AUTOSAVE says\n"
           "  autosave_interval=<s> autosave after s seconds of unsaved changes, instead of AUTOSAVE's 1 or 5 min;\n"
           "                        while music plays, 5 min at least\n"
           "  document=0            no project at all (no files written)\n"
           "  linux: jack=off, jack_library=<path>, jack_client=<name>, jack_connect=0, jack_midi=0\n"
           "  linux: display=none|x11|wayland (default wayland when WAYLAND_DISPLAY is set), window_scale=1|1.6\n"
           "  linux: network_interface=<name> (PRO DJ LINK), realtime=off, rtkit=0, logind=0, dbus_library=off\n"
           "  headless: display=offscreen, clock=virtual, data_root=<dir>\n";
}
} // namespace app
