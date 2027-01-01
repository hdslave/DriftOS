#include "plugin/clap/Events.h"
#include <catch_amalgamated.hpp>

TEST_CASE("CLAP output separates generated notes, MIDI note-offs and voice completion", "[clap][routing]")
{
    plugin::clap::OutputEvents out;
    const auto* list = out.list();
    clap_event_note_t e {};
    e.header.size = sizeof e;
    e.header.type = CLAP_EVENT_NOTE_ON;
    e.header.flags = CLAP_EVENT_DONT_RECORD;
    e.header.time = 41;
    e.key = 77;
    e.note_id = 34;
    e.channel = 2;
    e.velocity = 0.5;
    REQUIRE(list->try_push(list, &e.header));
    e.header.type = CLAP_EVENT_NOTE_END;
    REQUIRE(list->try_push(list, &e.header));
    CHECK(out.noteEnds() == 1);
    REQUIRE(out.notes().count == 1);
    const auto& note = out.notes().events[0];
    CHECK(note.frame == 41);
    CHECK(note.id == 34);
    CHECK(note.key == 77);
    CHECK(note.velocity == 64);
    CHECK_FALSE(note.record);
    clap_event_midi_t m {};
    m.header.size = sizeof m;
    m.header.type = CLAP_EVENT_MIDI;
    m.data[0] = 0x92;
    m.data[1] = 77;
    REQUIRE(list->try_push(list, &m.header));
    CHECK(out.notes().events[1].velocity == 0);
    CHECK(out.notes().events[1].channel == 2);
    m.data[2] = 100;
    REQUIRE(list->try_push(list, &m.header));
    CHECK(out.notes().events[2].velocity == 100);
    CHECK(out.notes().events[2].record);
    m.data[0] = 0x82;
    REQUIRE(list->try_push(list, &m.header));
    CHECK(out.notes().events[3].velocity == 0);
    m.header.size = sizeof(clap_event_header_t);
    CHECK_FALSE(list->try_push(list, &m.header));
    e.header.type = CLAP_EVENT_NOTE_CHOKE;
    e.key = -1;
    REQUIRE(list->try_push(list, &e.header));
    CHECK(out.notes().reset);
    out.clear();
    CHECK_FALSE(out.notes().reset);
    CHECK(out.notes().count == 0);
    e.header.type = CLAP_EVENT_NOTE_ON;
    e.key = 57;
    for (std::size_t i = 0; i < out.notes().events.size(); ++i)
        REQUIRE(list->try_push(list, &e.header));
    CHECK_FALSE(list->try_push(list, &e.header));
    CHECK(out.notes().reset);
    CHECK(out.dropped() == 1);
}

TEST_CASE("Capture drops echoed CLAP and MIDI input without losing a different part", "[clap][routing]")
{
    plugin::clap::InputEvents in;
    plugin::clap::NoteEcho filter;
    engine::notes::PluginNotes raw, generated;
    REQUIRE(in.note(CLAP_EVENT_NOTE_ON, 0, 22, 0, 3, 74, 1.0));
    REQUIRE(in.midi(1, 0, 0x9f, 52, 70));
    REQUIRE(raw.add({0, 3, 74, 127, true, 22}));
    REQUIRE(raw.add({1, 15, 52, 70, true}));
    REQUIRE(raw.add({2, 4, 74, 90, true, 23}));
    filter.collect(in, raw, generated);
    REQUIRE(generated.count == 1);
    CHECK(generated.events[0].channel == 4);
    in.clear();
    for (auto& e : raw.events)
        e.velocity = 0;
    filter.collect(in, raw, generated);
    REQUIRE(generated.count == 1);
    CHECK(generated.events[0].id == 23);
}
