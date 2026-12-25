#include "midi/Guides.h"
#include "midi/PresetCatalog.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using Type = midi::GuideControl::Type;

namespace
{
std::string readPresetIndex()
{
    std::ifstream resource(APP_SOURCE_DIR "/resources/midi-guide/presets.tsv", std::ios::binary);
    REQUIRE(resource.good());
    std::ostringstream text;
    text << resource.rdbuf();
    return text.str();
}
} // namespace

TEST_CASE("MIDI guide CSV resolves CC, paired CC, and NRPN addresses", "[midi-guide]")
{
    const auto guide = midi::readGuide(
        "\xef\xbb\xbf" "section,parameter_name,cc_msb,cc_lsb,nrpn_msb,nrpn_lsb\r\n"
        "Filter,\"Cutoff, coarse\",17,,,\r\n"
        "Filter,\"Cutoff \"\"fine\"\"\",21,53,,\r\n"
        "Modulation,Envelope,,,8,6");
    REQUIRE(guide);
    const auto& c = guide.value();
    REQUIRE(c.size() == 3);
    CHECK(c[0].name == "Cutoff, coarse");
    CHECK(c[0].type == Type::Cc7);
    CHECK(c[0].number == 17);
    CHECK(c[1].name == "Cutoff \"fine\"");
    CHECK(c[1].type == Type::Cc14);
    CHECK(c[1].number == 21);
    CHECK(c[2].section == "Modulation");
    CHECK(c[2].type == Type::Nrpn);
    CHECK(c[2].number == 1030);
    CHECK_FALSE(midi::readGuide("parameter_name,cc_msb\nTest,2\n\""));
}

TEST_CASE("MIDI guide CSV labels fit a single-line readout and keep whole UTF-8 characters", "[midi-guide]")
{
    const std::string longPrefix(255, 'X');
    const auto guide = midi::readGuide(
        "section,parameter_name,cc_msb\r\n"
        "\" Filter\r\n Envelope \",\"  Attack\t time  \",16\r\n"
        "Filter," + longPrefix + "é and release,17\r\n"
        "Filter,\"   \",18");
    REQUIRE(guide);
    REQUIRE(guide.value().size() == 2);
    CHECK(guide.value()[0].section == "Filter Envelope");
    CHECK(guide.value()[0].name == "Attack time");
    CHECK(guide.value()[1].name == longPrefix);
    CHECK(guide.value()[1].number == 17);
}

TEST_CASE("MIDI trigger CSV keeps fixed drum notes and names in file order", "[midi-guide]")
{
    const auto map = midi::readTriggers(
        "\xef\xbb\xbf" "sound_name,note_number_min_value,note_number_max_value,note_number_default_value\r\n"
        "\"Kick, hard\",0,,\r\n"
        "Chromatic,20,60,\r\n"
        "Clap,40,40,127\r\n"
        "Clap soft,127,127,\r\n"
        "Invalid,36,,132\r\n");
    REQUIRE(map);
    REQUIRE(map.value().size() == 3);
    CHECK(map.value()[0].name == "Kick, hard");
    CHECK(map.value()[0].note == 0);
    CHECK(map.value()[1].note == 127);
    CHECK(map.value()[2].note == 127);
    CHECK_FALSE(midi::readTriggers("parameter_name,cc_msb\nKick,2\n"));
    CHECK_FALSE(midi::readTriggers("sound_name,note_number_default_value\n\"Kick,36\n"));
}

TEST_CASE("bundled synth name index finds partial manufacturer and device terms", "[midi-guide]")
{
    midi::PresetCatalog catalog {readPresetIndex()};
    REQUIRE(catalog.devices().size() == 473);
    std::vector<int> hits;
    const auto expectDevice = [&](std::string_view query, std::string_view key) {
        catalog.search(query, hits);
        REQUIRE(hits.size() == 1);
        REQUIRE(hits.front() >= midi::PresetCatalog::kFirstDeviceItem);
        CHECK(catalog.devices()[static_cast<std::size_t>(hits.front() - midi::PresetCatalog::kFirstDeviceItem)].key == key);
    };
    expectDevice("XD korG minilo", "KORG/minilogue xd");
    expectDevice("ROLAND sh01a", "Roland/SH-01A");
    expectDevice("perkons ERICA", "Erica Synths/PĒRKONS HD-01");
    expectDevice("Flame MÄANDER", "Flame/Mäander");
    expectDevice("ACCESS snow", "Access/Virus TI Snow");
    expectDevice("indigo2 redback", "Access/Virus Indigo 2 Redback");
    expectDevice("virusti2 desktop", "Access/Virus TI2");
    expectDevice("TI2 Polar", "Access/Virus TI2 Polar");
    expectDevice("access rack classic", "Access/Virus Rack Classic");

    for (const auto query : {"Virus TI", "Access Virus TI Desktop", "Virus TI2"})
    {
        CAPTURE(query);
        const auto key = std::string_view(query).ends_with("2") ? "Access/Virus TI2" : "Access/Virus TI";
        const auto* device = catalog.find(key);
        REQUIRE(device != nullptr);
        catalog.search(query, hits);
        REQUIRE(hits.size() > 1);
        CHECK(hits.front() == (device - catalog.devices().data()) + midi::PresetCatalog::kFirstDeviceItem);
    }

    catalog.search("- /", hits);
    CHECK(hits.empty());
    catalog.search("pioneer as-1", hits);
    CHECK(hits == std::vector<int> {midi::PresetCatalog::kAs1Item});
    catalog.search("generic midi", hits);
    REQUIRE_FALSE(hits.empty());
    CHECK(hits.front() == midi::PresetCatalog::kGenericItem);
    // The TORAIZ AS-1 is first of the list and of every search it matches as well as another device does.
    for (const auto query : {"", "a", "as", "as1", "as-1", "AS-1", "to", "toraiz", "pioneer"})
    {
        CAPTURE(query);
        catalog.search(query, hits);
        REQUIRE_FALSE(hits.empty());
        CHECK(hits.front() == midi::PresetCatalog::kAs1Item);
    }
    catalog.search("roland minilogue", hits);
    CHECK(hits.empty());
    catalog.search("", hits);
    CHECK(hits.size() == catalog.devices().size() + midi::PresetCatalog::kFirstDeviceItem);
}

TEST_CASE("bundled Virus profiles map Page A controls for each hardware model", "[midi-guide]")
{
    midi::PresetCatalog catalog {readPresetIndex()};
    constexpr std::array models {
        "A", "B", "C", "Classic", "Indigo", "Indigo 2", "Indigo 2 Redback", "KB", "KC",
        "Rack Classic", "Rack XL", "TI", "TI Keyboard", "TI Polar", "TI Snow",
        "TI2", "TI2 Darkstar", "TI2 Keyboard", "TI2 Polar",
    };
    std::vector<int> hits;
    catalog.search("access virus", hits);
    REQUIRE(hits.size() == models.size());
    for (const std::string_view model : models)
    {
        CAPTURE(model);
        const auto* device = catalog.find("Access/Virus " + std::string(model));
        REQUIRE(device != nullptr);
        const auto controls = catalog.controls(*device);
        const auto label = [&](int cc) -> std::string_view {
            const auto found = std::find_if(controls.begin(), controls.end(), [cc](const auto& control) {
                return control.type == Type::Cc7 && control.number == cc;
            });
            return found == controls.end() ? std::string_view {} : found->name;
        };
        REQUIRE(controls.size() >= 90);
        if (model == "A")
        {
            CHECK(label(40) == "Cutoff");
            CHECK(label(39).empty());
            continue;
        }
        CHECK(controls.front().number == 40);
        CHECK(controls[1].number == 42);
        CHECK(label(40) == "Filter 1 Cutoff");
        CHECK(label(42) == "Filter 1 Resonance");
        if (model.starts_with("TI"))
        {
            CHECK(label(38).empty());
            CHECK(label(50) == "Ring Mod Level");
            CHECK(label(97).empty());
            CHECK(label(113) == "Delay Send");
            CHECK(label(116) == "Delay LFO Rate");
        }
        else
        {
            CHECK(label(38) == "Ring Mod Level");
            CHECK(label(50).empty());
            CHECK(label(97) == "Unison Mode");
            CHECK(label(113) == "Delay / Reverb Send");
        }
        if (model == "KB" || model == "TI2 Darkstar")
            CHECK(label(122) == "Keyboard Local");
        if (model == "Rack Classic" || model == "TI Snow")
            CHECK(label(122).empty());
    }
}
