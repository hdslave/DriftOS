// The unit's codec map and conversions, the analog loop's DAC law, the MIDI hardware helpers, the USB-B gadget switch
// and the IRQ / kthread placement parsers.
#include "base/threads/ThreadMap.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/IrqPlan.h"
#include "platform/imx6/io/UnitMidi.h"
#include "platform/imx6/io/UsbGadget.h"
#include "platform/imx6/system/Imx6Storage.h"
#include "platform/shared/audio/PcmFormat.h"

#include <catch_amalgamated.hpp>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <vector>

using namespace platform::imx6::io;
namespace fs = std::filesystem;

namespace
{
fs::path tempDir(const char* name)
{
    auto d = fs::path(APP_ARTIFACT_DIR) / "platform_imx6" / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}
} // namespace

TEST_CASE("imx6 USB CONNECT follows real mounts including a protected boot stick and its data bind")
{
    using namespace platform::imx6;
    UsbMounts usb;
    std::vector<hal::Volume> disks {{"internal", "INTERNAL", "/mnt/emmc", "vfat", false, false}};
    const std::string boot = "/media/usb1/sda1";
    usb.refresh({}, disks, boot);
    CHECK(usb.roots.empty());
    CHECK_FALSE(usb.bootMounted);
    disks.push_back({"extra", "EXTRA", boot + "0", "vfat", true, true});
    usb.refresh({}, disks, boot);
    CHECK(usb.roots == std::vector<std::string> {boot + "0"});
    CHECK_FALSE(usb.bootMounted);
    disks.push_back({"boot", "BOOT", boot, "vfat", true, false});
    usb.refresh({}, disks, boot + "/apps");
    CHECK(usb.bootMounted);
    CHECK(usb.roots == std::vector<std::string> {boot + "0", boot, "/root/data"});
    CHECK(holdsBootStick(boot, boot));
    CHECK_FALSE(holdsBootStick(boot, boot + "0"));
    disks.resize(1);
    const std::vector<platform::shared::linux_sys::MountEntry> mounts {{8, 1, "/mnt/stick", "rw", "vfat", "/dev/sda1"}};
    usb.refresh(mounts, disks, "/mnt/stick");
    CHECK(usb.bootMounted);
    CHECK(usb.roots == std::vector<std::string> {"/mnt/stick", "/root/data"});
    usb.refresh(mounts, disks, "/mnt/stick/apps");
    CHECK(usb.bootMounted);
    CHECK(usb.roots == std::vector<std::string> {"/mnt/stick", "/root/data"});
    usb.refresh({}, disks, "/mnt/stick");
    CHECK(usb.roots.empty());
    CHECK_FALSE(usb.bootMounted);
}

TEST_CASE("imx6 USB STOP protects aliases and checks mount identity again after sync")
{
    using namespace platform::imx6;
    using Table = std::vector<platform::shared::linux_sys::MountEntry>;
    const std::string path = "/media/usb1";
    const Table before {{8, 1, path, "rw", "vfat", "/dev/sda1", 42}};
    CHECK(sameEjectTarget(before, before, path));
    CHECK_FALSE(holdsAppStorage(before, path, "/media/usb10", "/root/data/driftos"));
    CHECK(holdsAppStorage(before, path, "", path + "/data"));
    CHECK_FALSE(sameEjectTarget(before, {}, path));
    auto after = before;
    after.front().mountId++;
    CHECK_FALSE(sameEjectTarget(before, after, path));
    after = before;
    after.front().minor++;
    CHECK_FALSE(sameEjectTarget(before, after, path));
    after = before;
    after.push_back({8, 2, path, "rw", "vfat", "/dev/sda2", 43});
    CHECK_FALSE(sameEjectTarget(before, after, path));
    CHECK_FALSE(sameEjectTarget(after, before, path));
    after.back() = {8, 1, "/root/data", "rw", "vfat", "/dev/sda1", 44};
    CHECK(holdsAppStorage(after, path, "", ""));
    CHECK_FALSE(sameEjectTarget(before, after, path));
    after.back().mountPoint = "/mnt/stick";
    CHECK(holdsAppStorage(after, path, "/mnt/stick/apps", ""));
    CHECK_FALSE(sameEjectTarget(before, after, path));
    after.back().minor = 2;
    CHECK_FALSE(holdsAppStorage(after, path, "/mnt/stick", ""));
    CHECK(sameEjectTarget(before, after, path));
}

TEST_CASE("imx6: started from the internal storage, a USB stick is an ordinary one")
{
    using namespace platform::imx6;
    const std::string boot = "/mnt/emmc/sp16boot", data = "/root/data/driftos", stick = "/media/usb1/sda1";
    const std::vector<platform::shared::linux_sys::MountEntry> mounts {
        {179, 1, "/mnt/emmc", "rw", "vfat", "/dev/mmcblk0p1", 40}, {8, 1, stick, "rw", "vfat", "/dev/sda1", 41},
        {179, 1, "/root/data", "rw", "vfat", "/dev/mmcblk0p1", 42}}; // <boot>/data over /root/data
    CHECK_FALSE(holdsAppStorage(mounts, stick, boot, data));
    CHECK(holdsAppStorage(mounts, "/mnt/emmc", boot, data));
    CHECK(sameEjectTarget(mounts, mounts, stick));
    CHECK(holdsAppStorage(mounts, stick, stick, data)); // started from the stick
}

TEST_CASE("imx6 codec: the TDM map carries both halves of the DAC words")
{
    const float main[] = {0.5f, -1.0f, 1.25f, -1.25f, 0x1p-31f, 0x1.8p-31f, 0x1p-32f, -0x1.8p-31f,
                          std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity(), 0.0f, 0x1.8p-31f};
    const float out3[std::size(main)] = {0.25f, 0.5f, -0.25f};
    const std::array<const float*, 3> channels{main, nullptr, out3};
    std::array<std::int16_t, std::size(main) * 16> out{};
    packTdm(channels, static_cast<int>(std::size(main)), platform::imx6::boards::kTdmMap, 1.0f, out.data());
    auto word = [&](int frame, int slot)
    {
        const auto i = static_cast<std::size_t>(frame * 16 + slot);
        return (static_cast<std::uint32_t>(static_cast<std::uint16_t>(out[i])) << 16) |
               static_cast<std::uint16_t>(out[i + 1]);
    };
    CHECK(word(0, 12) == 0x40000000u);
    CHECK(word(1, 12) == 0x80000000u);
    CHECK(word(2, 12) == 0x7FFFFFFFu);
    CHECK(word(3, 12) == 0x80000001u);
    CHECK(word(4, 12) == 1);
    CHECK(word(5, 12) == 2);
    CHECK(word(6, 12) == 0);
    CHECK(word(7, 12) == 0xFFFFFFFEu);
    CHECK(word(8, 12) == 0);
    CHECK(word(9, 12) == 0x7FFFFFFFu);
    CHECK(word(10, 12) == 0x80000001u);
    CHECK(word(12, 12) == 2); // same tie in the scalar remainder
    CHECK(word(0, 8) == 0x20000000u);
    CHECK(word(2, 8) == 0xE0000000u);
    CHECK(word(0, 14) == 0);
}

TEST_CASE("imx6 codec: PHONES clips to S24 and trails by 64 frames across unequal periods")
{
    PhonesOutput phones;
    const float left[] = {1.25f, -1.25f, 0.5f, -0.5f, 0x1p-24f, 0x1.8p-23f};
    std::array<std::int32_t, 2 * 71> out{};
    phones.pack(left, nullptr, 6, 1.0f, out.data());
    phones.pack(nullptr, nullptr, 43, 1.0f, out.data() + 12);
    phones.pack(nullptr, nullptr, 22, 1.0f, out.data() + 98);
    CHECK(std::all_of(out.begin(), out.begin() + 128, [](auto word) { return word == 0; }));
    const std::array<std::int32_t, 6> expected{8388607, -8388608, 4194304, -4194304, 0, 2};
    for (std::size_t i = 0; i < expected.size(); ++i)
    {
        CHECK(out[128 + 2 * i] == expected[i]);
        CHECK(out[129 + 2 * i] == 0);
    }
    phones.pack(left, left, 6, 1.0f, out.data());
    phones.reset();
    phones.pack(nullptr, nullptr, 71, 1.0f, out.data());
    CHECK(std::all_of(out.begin(), out.end(), [](auto word) { return word == 0; }));
}

TEST_CASE("imx6 codec: output dither leaves digital silence exact")
{
    constexpr int frames = 128;
    std::array<float, frames> quiet{};
    std::array<const float*, 2> pointers{quiet.data(), quiet.data()};
    std::array<std::int16_t, frames * platform::imx6::boards::kMainPcmChannels> out{};
    Dither dither;
    packTdm(pointers, frames, platform::imx6::boards::kTdmMap, 1.0f, out.data(), &dither);
    CHECK(std::all_of(out.begin(), out.end(), [](auto word) { return word == 0; }));
    quiet.fill(0.49f / 32767.0f);
    packTdm(pointers, frames, platform::imx6::boards::kTdmMap, 1.0f, out.data(), &dither);
    CHECK(std::any_of(out.begin(), out.end(), [](auto word) { return word != 0; }));
}

TEST_CASE("imx6 codec: audio_map corrects the slots; bad text leaves the map alone")
{
    auto map = platform::imx6::boards::kTdmMap;
    REQUIRE(parseTdmMap("out34:9/11,out56:5/7", map));
    CHECK(map[1].left == 9);
    CHECK(map[1].right == 11);
    CHECK(map[2].left == 5);
    CHECK(map[0].left == 12); // untouched
    for (const char* bad : {"main", "main:1", "main:1/x", "phones:1/2", "main:16/2", "main:-1/2"})
    {
        INFO(bad);
        auto m = platform::imx6::boards::kTdmMap;
        CHECK_FALSE(parseTdmMap(bad, m));
        CHECK(m[0].left == 12);
    }
    CHECK(parseTdmMap("", map));
}

TEST_CASE("imx6 codec: PHONES / LINE IN are S24_LE low-aligned round trips")
{
    const float l[] = {0.5f, -0.25f, 1.5f}, r[] = {-1.0f, 0.0f, 0.125f};
    std::int32_t inter[6];
    packS24(l, r, 3, 1.0f, inter);
    CHECK(inter[0] == platform::shared::toS24(0.5f));
    CHECK(inter[4] == 8388607); // clipped
    CHECK((static_cast<std::uint32_t>(inter[1]) & 0xff000000u) == 0xff000000u); // sign-extended negative
    float lo[3], ro[3];
    unpackS24(inter, 3, lo, ro);
    CHECK(std::abs(lo[1] + 0.25f) < 1e-6f);
    CHECK(std::abs(ro[2] - 0.125f) < 1e-6f);
    inter[2] = static_cast<std::int32_t>(0x7f000000 | (inter[2] & 0xffffff)); // garbage in the padding byte
    unpackS24(inter, 3, lo, ro);
    CHECK(std::abs(lo[1] + 0.25f) < 1e-6f);
}

TEST_CASE("imx6 analog loop: the HP CUTOFF DAC law stays in the calibrated span")
{
    CHECK(hpCutoffDacCode(0) == 4);
    CHECK(hpCutoffDacCode(1023) == 3276);
    CHECK(hpCutoffDacCode(-5) == 4);
    CHECK(hpCutoffDacCode(5000) == 3276);
    CHECK(hpCutoffDacCode(512) == 414); // 4 + 3272·(512/1023)³
    unsigned last = 0;
    for (int v = 0; v <= 1023; ++v)
    {
        CHECK(hpCutoffDacCode(v) >= last);
        last = hpCutoffDacCode(v);
    }
    CHECK(kNormalFilterSelectLevel == 0);
    CHECK(dacWriteOk(0));
    CHECK(dacWriteOk(2));
    CHECK_FALSE(dacWriteOk(-1));
}

TEST_CASE("imx6 midi: the unit's cards, slots and the DIN realtime queue")
{
    CHECK(classifyMidiCard("snddinmidi", "") == UnitPort::Din);
    CHECK(classifyMidiCard("x", "snd-din-midi") == UnitPort::Din);
    CHECK(classifyMidiCard("gmidi", "") == UnitPort::Usb);
    CHECK(classifyMidiCard("USB", "UM-ONE") == UnitPort::None);
    CHECK(unitFixedSlot(UnitPort::Din) == 0);
    CHECK(unitFixedSlot(UnitPort::Usb) == 1);
    CHECK(unitFixedSlot(UnitPort::None) == -1);
    const std::pair<int, int> codes[] = {{0xF8, 0}, {0xFA, 1}, {0xFB, 2}, {0xFC, 3}, {0xFE, 4}, {0xFF, 5}, {0x90, -1}, {0xF9, -1}};
    for (auto [status, code] : codes)
        CHECK(dinRealtimeCode(static_cast<std::uint8_t>(status)) == code);

    static int calls;
    static int failWith;
    static int failTimes;
    auto submit = +[](int, std::uint32_t*) noexcept {
        ++calls;
        if (failTimes-- > 0)
        {
            errno = failWith;
            return -1;
        }
        return 0;
    };
    calls = 0, failTimes = 0;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::Queued);
    calls = 0, failWith = EINTR, failTimes = 2;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::Queued);
    CHECK(calls == 3);
    failWith = EAGAIN, failTimes = 1;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::RawThisTime);
    failWith = ESRCH, failTimes = 1;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::Disable);
    failWith = EINTR, failTimes = 100;
    CHECK(queueDinRealtime(3, 0, submit) == QueueResult::RawThisTime);

    const auto dir = tempDir("thru");
    const auto file = (dir / "midi_through").string();
    std::ofstream(file) << "0";
    REQUIRE(setDinHardwareThru(true, file.c_str()));
    std::string text;
    std::ifstream(file) >> text;
    CHECK(text == "1");
    CHECK_FALSE(setDinHardwareThru(true, (dir / "missing" / "x").string().c_str()));
}

TEST_CASE("imx6 usb-b: the gadget probe, the host check and the switch commands")
{
    const auto root = tempDir("gadget");
    const auto modules = (root / "module").string();
    fs::create_directories(modules);
    CHECK(probeUsbGadget(modules) == hal::UsbDeviceMode::Unavailable);
    fs::create_directories(root / "module" / "g_mass_storage2");
    CHECK(probeUsbGadget(modules) == hal::UsbDeviceMode::MassStorage);
    fs::create_directories(root / "module" / "g_midi2");
    CHECK(probeUsbGadget(modules) == hal::UsbDeviceMode::Midi);

    const auto udc = root / "udc";
    fs::create_directories(udc / "s1r72v27_udc");
    std::ofstream(udc / "s1r72v27_udc" / "state") << "not attached\n";
    CHECK_FALSE(usbHostConfigured(udc.string()));
    std::ofstream(udc / "s1r72v27_udc" / "state") << "configured\n";
    CHECK(usbHostConfigured(udc.string()));
    CHECK_FALSE(usbHostConfigured((root / "none").string()));

    using M = hal::UsbDeviceMode;
    CHECK(usbGadgetCommand(M::Midi, M::Midi, true).empty());
    CHECK(usbGadgetCommand(M::Midi, M::MassStorage, true) ==
          std::vector<std::string> {kUsbGadgetScript, "midi", "probe"});
    CHECK(usbGadgetCommand(M::MassStorage, M::Midi, true) ==
          std::vector<std::string> {kUsbGadgetScript, "mass_storage", "probe"});
    CHECK(usbGadgetCommand(M::Midi, M::Unavailable, false) == std::vector<std::string> {"modprobe", "g_midi2"});
    CHECK(usbGadgetCommand(M::MassStorage, M::Midi, false).empty());
    CHECK(usbGadgetCommand(M::Unavailable, M::Midi, true).empty());
}

TEST_CASE("imx6 usb-b: commands run in their directory, time out as a group, can be abandoned")
{
    const auto dir = tempDir("run");
    CHECK(runCommand({"sh", "-c", "pwd > out.txt; exit 3"}, dir.c_str(), 5000) == 3);
    std::string text;
    std::ifstream(dir / "out.txt") >> text;
    CHECK(fs::equivalent(text, dir));
    CHECK(runCommand({"sleep", "5"}, "/", 100) == -1); // killed at the timeout
    std::atomic<bool> abandon {true};
    CHECK(runCommand({"sleep", "1"}, "/", 5000, &abandon) == kAbandoned);
    CHECK(runCommand({}, "/", 100) == -1);
}

TEST_CASE("imx6 tuning: interrupts are placed by name and number, driver kthreads are found by stat")
{
    const char* text = "           CPU0       CPU1       CPU2       CPU3       \n"
                       " 34:        100          0          0          0       GIC  sdma\n"
                       " 59:       2000          0          0          0       GIC  IMX-uart\n"
                       " 58:          5          0          0          0       GIC  IMX-uart\n"
                       " 63:        700          0          0          0       GIC  spi_imx\n"
                       " 72:        800          0          0          0       GIC  ehci_hcd:usb1\n"
                       " 71:        900          0          0          0       GIC  galcore interrupt service\n"
                       "150:     322987          0          0          0       GIC  enet\n"
                       "IPI:          0          0          0          0  Timer broadcast interrupts\n"
                       "LOC:     123456     234567     345678     456789  Local timer interrupts\n"
                       "Err:          0\n";
    const auto lines = parseInterrupts(text);
    REQUIRE(lines.size() == 7);
    CHECK(lines[0].irq == 34);
    CHECK(lines[0].name == "sdma");
    CHECK(irqCore(lines[0]) == 1);
    CHECK(irqCore(lines[1]) == 2); // UART2 by number
    CHECK(irqCore(lines[2]) == 0); // another UART
    CHECK(irqCore(lines[3]) == 2);
    CHECK(irqCore(lines[4]) == 2);
    CHECK(lines[5].name == "service");
    CHECK(irqCore(lines[5]) == 0);
    CHECK(lines[6].irq == 150); // as the unit lists it (stock 1.60, 2026-11-19)
    CHECK(lines[6].name == "enet");
    CHECK(irqCore(lines[6]) == 2);
    // The Ethernet interrupt belongs beside the network sender.
    CHECK(base::threads::unitThreadMap()[base::threads::Role::DriftNet].cores == 1u << kEthernetCore);

    // /proc/<pid>/stat: 52 fields on 3.0; rt_priority is field 40, policy 41.
    std::string stat = "812 (subucom_spi0.1) S 2 0 0 0 -1 2216722496";
    for (int f = 10; f <= 39; ++f)
        stat += " 0";
    stat += " 98 1 0 0 0";
    const auto s = parseStat(stat);
    REQUIRE(s.ok);
    CHECK(s.comm == "subucom_spi0.1");
    CHECK(s.rtPriority == 98);
    CHECK(s.policy == 1);
    CHECK(isInputDriverThread(s));
    auto other = s;
    other.comm = "kworker/0:1";
    CHECK_FALSE(isInputDriverThread(other));
    other = s;
    other.policy = 0;
    CHECK_FALSE(isInputDriverThread(other));
    CHECK_FALSE(parseStat("garbage").ok);
    CHECK(parseStat("1 (a b) S 0").comm == "a b");
}
